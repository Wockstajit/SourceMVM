#include "stdafx.h"
#include "Filmmaker/Environment/OwnedInterface.h"

#include "RenderSystemDX11Hooks.h"

#include "CampathDrawer.h"
#include "ViewportScaler.h"
#include "FisheyePass.h"
#include "ContactShadowPass.h"
#include "RenderPassCompositor.h"
#include "Filmmaker/Render/RenderWorldOnly.h"
#include "Filmmaker/Environment/EnvironmentRender.h"
#include "Filmmaker/Environment/EnvironmentGroundFog.h"
#include "Filmmaker/Environment/EnvironmentReflectionProbes.h" // wet film: CS2 probes and the tone curve
#include "Filmmaker/Lens/LensFx.h"
#include "Filmmaker/Lens/LensRain.h"
#include "Filmmaker/Heatmap/RoundHeatmap.h"
#include "Filmmaker/WorldWarp/WorldWarp.h"
#include "Filmmaker/WorldWarp/WorldWarpRender.h"
#include "Filmmaker/WorldDecals/WorldDecals.h"
#include "Filmmaker/WorldDecals/WorldDecalsRender.h"
#include "Filmmaker/EffectNodes/EffectNodes.h"
#include "Filmmaker/EffectNodes/EffectNodesRender.h"
#include "Filmmaker/EventFx/EventFx.h"
#include "Filmmaker/World/SunFx.h" // the lens flare's sun (SunFx_VisibleSunDirection)
#include "Filmmaker/Lens/LensSunLocator.h" // the lens flare's sun: the disc CS2 draws, found on the GPU
#include "Filmmaker/World/CustomShadowAtlas.h"
#include "DeathMsg.h"
#include "RenderServiceHooks.h"
#include "ReShadeAdvancedfx.h"
#include "Filmmaker/Render/RenderResolution.h"
#include "WrpConsole.h"
#include "CamIO.h"
#include "MirvFix.h"

#include "RenderCommands.h"
#include "StreamSettings.h"
#include "SceneSystem.h"

#include "Filmmaker/Filmmaker.h"

#include "../Shared/AfxDetours.h"
#include "../Shared/binutils.h"
#include "../Shared/ImageBufferThreadSafe.h"
#include "../Shared/FileTools.h"
#include "../Shared/GrowingBufferPoolThreadSafe.h"
#include "../Shared/ImageTransformer.h"
#include "../Shared/RecordingSettings.h"
#include "../Shared/AfxOutStreams.h" // FFmpeg diagnostics from the failing capture worker
#include "Filmmaker/Debug/MvmDebugLog.h" // MvmDebugLog_* (render.capsize RE probe)
#include "Filmmaker/Debug/GpuPassProfiler.h" // GPU_PASS_SCOPE, the GPU pass profile
#include "Filmmaker/Render/VpScaleBreakMath.h" // every scaled-preview break, numbered (vpscale.break)
#include "Filmmaker/Window/WindowResize.h"        // WindowResize_GetClientSize: is the frame stretched?
#include "Filmmaker/Community/BugReport.h" // BugReport_Record: device creations in every crash report
#include "Filmmaker/Render/RenderTargetProbe.h"   // CreateTexture2D stack probe (render-res RE)
#include "Filmmaker/Render/RenderEngineSize.h"    // scaled scene target dimensions (raster probe)
#include "Filmmaker/Render/RenderViewportRecordProbe.h" // recording-side viewport-owner probe
#include "Filmmaker/Render/RenderSupersample.h"   // scene supersampling (viewport interception)
#include "Filmmaker/Render/WorldDepthExtentMath.h" // the rendered part of the world depth (FSR)
#include "Filmmaker/Render/RenderPlayersOnlyGreen.h"
#include "Filmmaker/Render/RenderPlayerMatte.h" // dedicated subject-pass bracket
#include "Filmmaker/Render/RenderCommand.h"       // Render_IsJobActive: a render is never held to -mvmMaxFps
#include "Filmmaker/Render/RenderHdrCapture.h"    // pre-tonemap HDR frame grab -> EXR
#include "Filmmaker/World/AutoExposure.h"         // eye adaptation meter (before-UI boundary)
#include "UiInputGate.h" // pause-menu render-pass stamp for the director input gate
#include "Filmmaker/World/SkyGpuProbe.h"           // bounded sky draw / constant-buffer discovery
#include "Filmmaker/Environment/EnvironmentFoliage.h"
#include "Filmmaker/Environment/EnvironmentViewmodel.h"
#include "Filmmaker/Environment/EnvironmentAnimatedCasters.h"
#include "Filmmaker/Relight/RelightProbes.h"
#include "Filmmaker/Relight/Relight.h"
#include "Filmmaker/Relight/RelightLightEditor.h"
#include "Filmmaker/Relight/RelightLightmap.h"
#include "Filmmaker/Relight/RelightNativeCluster.h"
#include "Filmmaker/Environment/EnvironmentNativeMaterial.h"
#include "Filmmaker/Render/OwnShaderCreationScope.h"
#include "Filmmaker/RtLighting/RtGBufferMath.h"
#include "Filmmaker/RtLighting/RtLightingPipeline.h"
#include <optional>
#include "Filmmaker/Render/PostPassShared.h"
#include "Filmmaker/Render/RenderPixelStateLayer.h" // lit draws keep their inputs bound across a run
#include "Filmmaker/Render/RenderSceneCapture.h"
#include "Filmmaker/World/SmokeAppearance.h"
#include "Filmmaker/Environment/EnvironmentShadowMaps.h"
#include "Filmmaker/World/SkyOrient.h"
#include "Filmmaker/World/SkyGpuRotation.h"        // draw-time sky constant-buffer experiment
#include "Filmmaker/World/CustomShadowFx.h"
#include "Filmmaker/World/LightFx.h"
#include "Filmmaker/World/ShadowMapProbe.h"
#include "Filmmaker/Props/Props.h"
#include "Filmmaker/Props/SceneUndoClock.h"
#include "Filmmaker/Config/FilmmakerSettingsStore.h"
#include "Filmmaker/Movie/SceneKeys.h"
#include "MirvTime.h"
#include "Filmmaker/Ui/Host/NativeUiHost.h" // CS2's native UI: drawn over the back buffer before Present
#include "../Shared/RefCountedThreadSafe.h"
#include "../Shared/StringTools.h"
#include "../Shared/CamIO.h"
#include "../Shared/ConsolePrinter.h"

#include "../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../Deps/release/prop/cs2/sdk_src/public/icvar.h"
#include "../Deps/release/prop/cs2/sdk_src/public/tier1/iconvar.h"

#include "../Shaders/build/afx_depth_vs_5_0.h" // autogenerated
#include "../Shaders/build/afx_depth_ps_5_0.h" // autogenerated

#include <d3d11.h>
#define _XM_NO_INTRINSICS_
#include <DirectXMath.h>

#include <cstdlib>
#include <set>
#include <unordered_map>
#include <map>
#include <queue>
#include <list>
#include <mutex>
#include <shared_mutex>
#include <condition_variable>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <functional>
#include <intrin.h>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>
#include <optional>

#include <dxgi.h>
#include <dxgi1_4.h>

extern advancedfx::CThreadPool * g_pThreadPool;
extern advancedfx::CGrowingBufferPoolThreadSafe * g_pImageBufferPoolThreadSafe;

extern SOURCESDK::CS2::ISource2EngineToClient * g_pEngineToClient;
extern SOURCESDK::CS2::ICvar * SOURCESDK::CS2::g_pCVar;

extern void ExecuteClientCmd(const char * value);

int g_iRenderContextDebug = 0;

CRenderCommands g_RenderCommands;

// Camera-editor scaled-preview viewport. Created/released with the device alongside
// g_CampathDrawer; driven through the AfxViewportScaler bridge at the bottom of this file.
CViewportScaler g_ViewportScaler;

// Standalone fisheye barrel-distortion post-process. Same lifecycle as g_ViewportScaler; driven
// through the AfxFisheye bridge at the bottom of this file.
CFisheyePass g_FisheyePass;

bool g_bEnableReShade = true;
bool g_bReShadeCompositeSmoke = true;
bool g_bCompositeSmoke = false;
bool g_bExpectPresent = false;
ID3D11RenderTargetView* g_BeforeUiRT = nullptr;
Filmmaker::Environment::Frame g_EnvironmentFrame; // pass-local snapshot, render thread only
// The smokes for depth of field while the Environment (which normally collects them) is off. Render thread.
std::vector<Filmmaker::Environment::SmokeVolume> g_LensSmokes;

// ---- hook cost accounting --------------------------------------------------------------------
// `mirv_filmmaker health` reports how much of a frame the detours themselves take, EXCLUDING
// the native calls they forward to. Everything is accumulated on the render thread and
// sampled on selected frames (every frame during mvm_debug), so a frame-rate complaint can be split into "the hook" and
// "the game" without a profiler.
namespace {
struct HookCostAccum {
    std::atomic<long long> drawTotal{0}, drawNative{0}, presentTotal{0}, environmentTotal{0};
    // Inside drawTotal: the Lighting pipeline's per-draw check, its extra redraws, and the animated-caster pass.
    std::atomic<long long> drawBegin{0}, drawExtra{0}, drawCaster{0};
    std::atomic<unsigned> draws{0};
};
HookCostAccum g_hookCostAccum;
// Thousands of draws need no stopwatch on ordinary frames. Keep bounded diagnostic samples;
// full mvm_debug logging opts into every frame. Frame intervals are always measured separately.
std::atomic<bool> g_collectHookCost{true};
unsigned g_hookCostFrame = 0;
ULONGLONG g_hookCostSampleAt = 0;
std::mutex g_hookCostMutex;
RenderHookCost g_hookCostSample{};
enum class RenderPhase : unsigned char { NotStarted, EngineFrame, BeforeUi, Environment, ReShade, BeforePresent, EnginePresent, AfterPresent };
// Pack phase + timestamp into one atomic so a heartbeat never combines two transitions.
std::atomic<unsigned long long> g_renderProgress{0}, g_renderLastFrameTick{0};
std::atomic<unsigned long long> g_completedPresents{0};
void NoteCompletedPresent(HRESULT result, UINT flags) {
    if (result == S_OK && !(flags & DXGI_PRESENT_TEST))
        g_completedPresents.fetch_add(1, std::memory_order_relaxed);
}
void NoteRenderPhase(RenderPhase phase) {
    g_renderProgress.store((GetTickCount64() << 8) | static_cast<unsigned char>(phase), std::memory_order_relaxed);
}
struct RenderProgressScope {
    RenderPhase previous;
    explicit RenderProgressScope(RenderPhase phase)
        : previous(static_cast<RenderPhase>(g_renderProgress.load(std::memory_order_relaxed) & 255)) { NoteRenderPhase(phase); }
    ~RenderProgressScope() { NoteRenderPhase(previous == RenderPhase::NotStarted ? RenderPhase::EngineFrame : previous); }
};
std::array<double,4096> g_frameIntervals{};
unsigned g_frameIntervalCount=0, g_frameIntervalNext=0;
long long g_frameIntervalPrevious=0;
struct QpcScope {
    std::atomic<long long>* acc; LARGE_INTEGER t0;
    explicit QpcScope(std::atomic<long long>& a)
        : acc(g_collectHookCost.load(std::memory_order_relaxed) ? &a : nullptr) {
        if (acc) QueryPerformanceCounter(&t0);
    }
    ~QpcScope() {
        if (!acc) return;
        LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
        acc->fetch_add(t1.QuadPart - t0.QuadPart, std::memory_order_relaxed);
    }
};
// RenderShaderCost, in QPC ticks. Many loader threads create shaders at once.
std::atomic<unsigned long long> g_shaderCount{0};
std::atomic<long long> g_shaderEngineTicks{0}, g_shaderHookTicks{0}, g_shaderMaxHookTicks{0};
long long QpcNow() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
void NoteShaderCreated(long long engineTicks, long long hookTicks) {
    g_shaderCount.fetch_add(1, std::memory_order_relaxed);
    g_shaderEngineTicks.fetch_add(engineTicks, std::memory_order_relaxed);
    g_shaderHookTicks.fetch_add(hookTicks, std::memory_order_relaxed);
    long long worst = g_shaderMaxHookTicks.load(std::memory_order_relaxed);
    while (hookTicks > worst && !g_shaderMaxHookTicks.compare_exchange_weak(worst, hookTicks, std::memory_order_relaxed)) {}
}
} // namespace
namespace Filmmaker::Environment {
bool BeginNativeMaterialDraw(ID3D11DeviceContext* ctx);
}
namespace {
// The Lighting pipeline's per-draw decision, and the animated-caster capture decision, timed apart
// from the rest of the draw detour (heartbeat "draw parts"): a lit scene's draw cost grew from 11
// to 76 ms per frame over minutes of playback on user machines (2026-10-13).
struct NativeMaterialScopes {
    Filmmaker::Environment::NativeMaterialSkyScope sky;
    Filmmaker::Environment::NativeMaterialSunScope sun;
    Filmmaker::Environment::NativeMaterialUnbakeScope unbake;
    Filmmaker::Environment::NativeMaterialLiveScope live;
    NativeMaterialScopes(ID3D11DeviceContext* ctx, bool enabled)
        : sky(ctx, enabled), sun(ctx, enabled), unbake(ctx, enabled), live(ctx, enabled) {}
};
struct OptionalNativeMaterialScopes {
    std::optional<NativeMaterialScopes> scopes;
    OptionalNativeMaterialScopes(ID3D11DeviceContext* ctx, bool enabled) {
        // A draw live lighting does not handle takes the engine's own bindings.
        if (!enabled) Filmmaker::PixelStateLayer::FlushIfIdle(Filmmaker::PixelStateLayer::End::Ineligible);
        if (enabled && Filmmaker::Environment::NativeMaterialDrawWorkNeeded())
            scopes.emplace(ctx, enabled);
    }
    bool Active() const { return scopes.has_value(); }
};
bool TimedBeginNativeMaterialDraw(ID3D11DeviceContext* ctx) {
    QpcScope cost(g_hookCostAccum.drawBegin);
    return Filmmaker::Environment::BeginNativeMaterialDraw(ctx);
}
bool TimedBeginAnimatedCasterDraw(ID3D11DeviceContext* ctx, UINT count, UINT instances,
                                 const Filmmaker::Environment::ViewmodelDrawRange* range) {
    QpcScope cost(g_hookCostAccum.drawCaster);
    return Filmmaker::Environment::BeginAnimatedCasterDraw(ctx, count, instances, range);
}
void HookCost_EndFrame() {
    const auto tick = GetTickCount64();
    g_renderLastFrameTick.store(tick, std::memory_order_relaxed);
    const bool sampled = g_collectHookCost.load(std::memory_order_relaxed);
    const unsigned stride = Filmmaker::MvmDebugLog_Active() ? 1 : 32;
    g_collectHookCost.store(++g_hookCostFrame % stride == 0, std::memory_order_relaxed);
    static double freq = 0; if (freq == 0) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); freq = double(f.QuadPart); }
    const double ms = 1000.0 / freq;
    const double drawTotal = g_hookCostAccum.drawTotal.exchange(0, std::memory_order_relaxed) * ms;
    const double drawNative = g_hookCostAccum.drawNative.exchange(0, std::memory_order_relaxed) * ms;
    const double present = g_hookCostAccum.presentTotal.exchange(0, std::memory_order_relaxed) * ms;
    const double environment = g_hookCostAccum.environmentTotal.exchange(0, std::memory_order_relaxed) * ms;
    const unsigned draws = g_hookCostAccum.draws.exchange(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_hookCostMutex);
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if(g_frameIntervalPrevious) {
        const double interval=(now.QuadPart-g_frameIntervalPrevious)*ms;
        if(interval>0) {
            g_frameIntervals[g_frameIntervalNext++%g_frameIntervals.size()]=interval;
            g_frameIntervalCount=(std::min)(g_frameIntervalCount+1,unsigned(g_frameIntervals.size()));
        }
    }
    g_frameIntervalPrevious=now.QuadPart;
    auto& c = g_hookCostSample;
    c.sampleStride = stride;
    if (!sampled) return;
    g_hookCostSampleAt = tick;
    c.drawHookMs = drawTotal - drawNative; c.drawNativeMs = drawNative; c.presentHookMs = present;
    c.environmentMs = environment; c.draws = draws;
    const double k = 0.05; // ~20 sampled frames; never decay missing samples to zero
    c.avgDrawHookMs += (c.drawHookMs - c.avgDrawHookMs) * k;
    c.avgPresentHookMs += (c.presentHookMs - c.avgPresentHookMs) * k;
    c.avgEnvironmentMs += (c.environmentMs - c.avgEnvironmentMs) * k;
    c.avgDrawBeginMs += (g_hookCostAccum.drawBegin.exchange(0, std::memory_order_relaxed) * ms - c.avgDrawBeginMs) * k;
    c.avgDrawExtraMs += (g_hookCostAccum.drawExtra.exchange(0, std::memory_order_relaxed) * ms - c.avgDrawExtraMs) * k;
    c.avgDrawCasterMs += (g_hookCostAccum.drawCaster.exchange(0, std::memory_order_relaxed) * ms - c.avgDrawCasterMs) * k;
}
} // namespace
RenderHookCost RenderHookCost_Sample() {
    std::lock_guard<std::mutex> lock(g_hookCostMutex);
    auto sample = g_hookCostSample;
    sample.sampleAgeMs = g_hookCostSampleAt ? GetTickCount64() - g_hookCostSampleAt : 0;
    return sample;
}
RenderShaderCost RenderShaderCost_Sample() {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    const double ms = 1000.0 / double(f.QuadPart);
    RenderShaderCost out;
    out.shaders = g_shaderCount.load(std::memory_order_relaxed);
    out.engineMs = g_shaderEngineTicks.load(std::memory_order_relaxed) * ms;
    out.hookMs = g_shaderHookTicks.load(std::memory_order_relaxed) * ms;
    out.maxHookMs = g_shaderMaxHookTicks.load(std::memory_order_relaxed) * ms;
    return out;
}
unsigned long long RenderCompletedPresents() { return g_completedPresents.load(std::memory_order_relaxed); }
RenderProgress RenderProgress_Sample() {
    const auto progress = g_renderProgress.load(std::memory_order_relaxed);
    const auto frame = g_renderLastFrameTick.load(std::memory_order_relaxed);
    const auto now = GetTickCount64();
    static const char* phases[] = {"not-started", "engine-frame", "before-ui", "environment", "reshade", "before-present", "engine-present", "after-present"};
    const unsigned phase = unsigned(progress & 255);
    RenderProgress out;
    out.started = frame != 0;
    out.phase = phase < sizeof(phases) / sizeof(phases[0]) ? phases[phase] : "unknown";
    const auto tick = progress >> 8;
    out.phaseAgeMs = tick && now >= tick ? now - tick : 0;
    out.frameAgeMs = frame && now >= frame ? now - frame : 0;
    return out;
}

extern ID3D11Device * g_pDevice;
extern IDXGISwapChain * g_pSwapChain;

namespace {

std::mutex g_DeviceMutex;
std::atomic<uint64_t> g_TargetRebuildGeneration{0};
std::atomic<uint64_t> g_LiveWorldRefStoredToken{0};
std::atomic<bool> g_SmokeTrackingActive{false};
std::atomic<bool> g_SkyRotationActive{false};
std::atomic<bool> g_SkyRotationNeedsRelease{false};
std::atomic<bool> g_EnvironmentActive{false};
std::atomic<bool> g_LensRainActive{false};
std::atomic<unsigned> g_EnvironmentGraceFrames{0};
bool g_SunLocatorTouchedThisFrame = false;

void RefreshHotPathFeatureFlags() {
    const auto smokeSnap = Filmmaker::SmokeAppearance::Snapshot();
    g_SmokeTrackingActive.store(smokeSnap.enabled, std::memory_order_relaxed);
    g_LensRainActive.store(Filmmaker::LensRain_Active(), std::memory_order_relaxed);
    const bool skyOverride = Filmmaker::SkyOrient_SkyEnabled()
        && (std::fabs(Filmmaker::SkyOrient_Yaw()) > 0.001f
            || std::fabs(Filmmaker::SkyOrient_Pitch()) > 0.001f
            || Filmmaker::SkyOrient_Mirror());
    const bool sunOverride = std::fabs(Filmmaker::LightFx_SunYaw()) > 0.001f
        || std::fabs(Filmmaker::LightFx_SunPitch()) > 0.001f
        || std::fabs(Filmmaker::SunFx_GlowSize() - 1.0f) > 0.001f;
    const bool nowSkyRot = skyOverride || sunOverride;
    const bool prevSkyRot = g_SkyRotationActive.exchange(nowSkyRot, std::memory_order_relaxed);
    if (prevSkyRot && !nowSkyRot)
        g_SkyRotationNeedsRelease.store(true, std::memory_order_relaxed);
}

std::mutex g_presentSnapshotMutex;
std::string g_presentSnapshotPath;
std::atomic<bool> g_presentSnapshotPending{false};

void Write24BitBmpFromBackBuffer(const std::string& pathUtf8) {
    if (!g_pSwapChain || !g_pDevice || pathUtf8.empty()) return;

    ID3D11Texture2D* backBuffer = nullptr;
    if (FAILED(g_pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&backBuffer)) || !backBuffer) {
        advancedfx::Warning("[snapshot] GetBuffer(0) failed.\n");
        return;
    }

    ID3D11DeviceContext* context = nullptr;
    g_pDevice->GetImmediateContext(&context);

    D3D11_TEXTURE2D_DESC desc = {};
    backBuffer->GetDesc(&desc);

    DXGI_FORMAT resolveFmt = desc.Format;
    if (resolveFmt == DXGI_FORMAT_B8G8R8A8_TYPELESS) resolveFmt = DXGI_FORMAT_B8G8R8A8_UNORM;
    else if (resolveFmt == DXGI_FORMAT_R8G8B8A8_TYPELESS) resolveFmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    else if (resolveFmt == DXGI_FORMAT_R10G10B10A2_TYPELESS) resolveFmt = DXGI_FORMAT_R10G10B10A2_UNORM;

    D3D11_TEXTURE2D_DESC staging = desc;
    staging.Format = resolveFmt;
    staging.Usage = D3D11_USAGE_STAGING;
    staging.BindFlags = 0;
    staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging.MiscFlags = 0;
    staging.SampleDesc.Count = 1;
    staging.SampleDesc.Quality = 0;

    ID3D11Texture2D* staged = nullptr;
    bool ok = false;
    if (context && SUCCEEDED(g_pDevice->CreateTexture2D(&staging, nullptr, &staged)) && staged) {
        if (desc.SampleDesc.Count > 1) {
            context->ResolveSubresource(staged, 0, backBuffer, 0, resolveFmt);
        } else {
            context->CopyResource(staged, backBuffer);
        }
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        const bool isBgra = (resolveFmt == DXGI_FORMAT_B8G8R8A8_UNORM || resolveFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
        const bool isRgba = (resolveFmt == DXGI_FORMAT_R8G8B8A8_UNORM || resolveFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
        const bool isRgb10 = (resolveFmt == DXGI_FORMAT_R10G10B10A2_UNORM);
        if ((isBgra || isRgba || isRgb10) && SUCCEEDED(context->Map(staged, 0, D3D11_MAP_READ, 0, &mapped))) {
            const UINT w = desc.Width, h = desc.Height;
            const uint32_t rowStride = ((w * 3u + 3u) & ~3u);
            const uint32_t pixelBytes = rowStride * h;
            std::vector<uint8_t> bmp(54 + pixelBytes, 0);

            bmp[0] = 'B'; bmp[1] = 'M';
            const uint32_t fileSize = 54u + pixelBytes;
            std::memcpy(bmp.data() + 2, &fileSize, 4);
            const uint32_t dataOff = 54u;
            std::memcpy(bmp.data() + 10, &dataOff, 4);
            const uint32_t infoSize = 40u;
            std::memcpy(bmp.data() + 14, &infoSize, 4);
            const int32_t biW = (int32_t)w, biH = (int32_t)h;
            std::memcpy(bmp.data() + 18, &biW, 4);
            std::memcpy(bmp.data() + 22, &biH, 4);
            const uint16_t planes = 1, bpp = 24;
            std::memcpy(bmp.data() + 26, &planes, 2);
            std::memcpy(bmp.data() + 28, &bpp, 2);
            std::memcpy(bmp.data() + 34, &pixelBytes, 4);

            const uint8_t* srcBase = (const uint8_t*)mapped.pData;
            for (UINT y = 0; y < h; ++y) {
                const uint8_t* srcRow = srcBase + (size_t)y * mapped.RowPitch;
                uint8_t* dstRow = bmp.data() + 54 + (size_t)(h - 1 - y) * rowStride;
                if (isBgra) {
                    for (UINT x = 0; x < w; ++x) {
                        dstRow[x * 3 + 0] = srcRow[x * 4 + 0];
                        dstRow[x * 3 + 1] = srcRow[x * 4 + 1];
                        dstRow[x * 3 + 2] = srcRow[x * 4 + 2];
                    }
                } else if (isRgba) {
                    for (UINT x = 0; x < w; ++x) {
                        dstRow[x * 3 + 0] = srcRow[x * 4 + 2];
                        dstRow[x * 3 + 1] = srcRow[x * 4 + 1];
                        dstRow[x * 3 + 2] = srcRow[x * 4 + 0];
                    }
                } else {
                    const uint32_t* p32 = (const uint32_t*)srcRow;
                    for (UINT x = 0; x < w; ++x) {
                        const uint32_t v = p32[x];
                        dstRow[x * 3 + 2] = (uint8_t)(((v >> 0) & 0x3FFu) >> 2);
                        dstRow[x * 3 + 1] = (uint8_t)(((v >> 10) & 0x3FFu) >> 2);
                        dstRow[x * 3 + 0] = (uint8_t)(((v >> 20) & 0x3FFu) >> 2);
                    }
                }
            }
            context->Unmap(staged, 0);

            int wlen = MultiByteToWideChar(CP_UTF8, 0, pathUtf8.c_str(), -1, nullptr, 0);
            if (wlen > 0) {
                std::wstring wpath((size_t)wlen - 1, L'\0');
                MultiByteToWideChar(CP_UTF8, 0, pathUtf8.c_str(), -1, wpath.data(), wlen);
                std::error_code ec;
                std::filesystem::path fp(wpath);
                if (fp.has_parent_path()) std::filesystem::create_directories(fp.parent_path(), ec);
                FILE* f = nullptr;
                if (_wfopen_s(&f, wpath.c_str(), L"wb") == 0 && f) {
                    ok = (std::fwrite(bmp.data(), 1, bmp.size(), f) == bmp.size());
                    std::fclose(f);
                }
            }
            if (ok) {
                advancedfx::Message("[snapshot] wrote %s (%ux%u fmt=%d)\n", pathUtf8.c_str(), w, h, (int)resolveFmt);
            } else {
                advancedfx::Warning("[snapshot] failed writing %s (fmt=%d)\n", pathUtf8.c_str(), (int)resolveFmt);
            }
        } else {
            advancedfx::Warning("[snapshot] Map failed or unsupported format %d.\n", (int)resolveFmt);
        }
    } else {
        advancedfx::Warning("[snapshot] CreateTexture2D(staging) failed.\n");
    }

    if (staged) staged->Release();
    if (context) context->Release();
    backBuffer->Release();
}

void CapturePresentSnapshotIfRequested() {
    if (!g_presentSnapshotPending.load(std::memory_order_acquire)) return;
    std::string path;
    {
        std::lock_guard<std::mutex> lk(g_presentSnapshotMutex);
        g_presentSnapshotPending.store(false, std::memory_order_release);
        if (g_presentSnapshotPath.empty()) return;
        path.swap(g_presentSnapshotPath);
    }
    Write24BitBmpFromBackBuffer(path);
}

} // namespace

void RenderSystemDX11_RequestPresentSnapshot(const char *pathUtf8) {
    if (!pathUtf8 || !*pathUtf8) return;
    std::lock_guard<std::mutex> lk(g_presentSnapshotMutex);
    g_presentSnapshotPath = pathUtf8;
    g_presentSnapshotPending.store(true, std::memory_order_release);
}
bool RenderGpuMemory_Sample(RenderGpuMemory& out) {
    ID3D11Device* device = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_DeviceMutex);
        device = g_pDevice;
        if (device) device->AddRef();
    }
    if (!device) return false;
    bool ok = false;
    IDXGIDevice* dxgiDevice = nullptr;
    if (SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDevice)) && dxgiDevice) {
        IDXGIAdapter* adapter = nullptr;
        if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter) {
            DXGI_ADAPTER_DESC desc = {};
            if (SUCCEEDED(adapter->GetDesc(&desc)))
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, out.adapter, (int)sizeof(out.adapter), nullptr, nullptr);
            IDXGIAdapter3* adapter3 = nullptr;
            if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), (void**)&adapter3)) && adapter3) {
                DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
                    out.usedBytes = info.CurrentUsage;
                    out.budgetBytes = info.Budget;
                    ok = true;
                }
                adapter3->Release();
            }
            adapter->Release();
        }
        dxgiDevice->Release();
    }
    device->Release();
    return ok;
}
void RenderFrameTiming_Reset() {
    std::lock_guard<std::mutex> lock(g_hookCostMutex);
    g_frameIntervalCount=g_frameIntervalNext=0;g_frameIntervalPrevious=0;
}
RenderFrameTiming RenderFrameTiming_Sample() {
    std::vector<double> values;
    { std::lock_guard<std::mutex> lock(g_hookCostMutex);
      values.assign(g_frameIntervals.begin(),g_frameIntervals.begin()+g_frameIntervalCount); }
    RenderFrameTiming out;out.samples=unsigned(values.size());if(values.empty())return out;
    for(double value:values){out.meanMs+=value;if(value>1000.0/30)++out.over33;}
    out.meanMs/=values.size();std::sort(values.begin(),values.end());
    auto percentile=[&](double p){return values[size_t(std::ceil(p*values.size()))-1];};
    out.p50Ms=percentile(.5);out.p95Ms=percentile(.95);out.p99Ms=percentile(.99);out.maxMs=values.back();
    return out;
}

extern SOURCESDK::VMatrix g_WorldToScreenMatrix; // engine's completed view, including Smooth View / TrueView
std::atomic<int> g_AfxCaptureWriterFailureCount{0};
// What the first writer failure since RecordStart was (AfxStreams_GetWriterFailure).
static std::mutex g_AfxCaptureWriterFailureMutex;
static AfxStreamWriterFailure g_AfxCaptureWriterFailure;
// Writer thread: counts a failure and keeps the first one's reason.
static void AfxNoteWriterFailure(const char* reason) {
	std::lock_guard<std::mutex> lock(g_AfxCaptureWriterFailureMutex);
	if (g_AfxCaptureWriterFailureCount.load(std::memory_order_relaxed) == 0)
		g_AfxCaptureWriterFailure = {reason, advancedfx::FfmpegErrorTail_Get()};
	g_AfxCaptureWriterFailureCount.fetch_add(1, std::memory_order_release);
}
// Diagnostic (mirv_filmmaker render waitpresent 1): force r_wait_on_present during a recording, as
// the inherited recorder always did. Off by default: see RecordStart.
std::atomic<bool> g_RecordWaitOnPresent{false};
std::atomic<unsigned> g_playersOnlyGreenSkyGpuSkips{0};

class CAfxCapture {
public:
    enum CaptureType_e {
        CaptureType_Default,
        CaptureType_Rgba,
        CaptureType_Depth24
    };

    CAfxCapture(class advancedfx::COutVideoStreamCreator* pOutVideoStreamCreator, CaptureType_e captureType)
     : m_pOutVideoStreamCreator(pOutVideoStreamCreator)
     , m_CaptureType(captureType)
    {
        m_pOutVideoStreamCreator->AddRef();
        m_ProcessingThread = std::thread(&CAfxCapture::ProcessingThreadFunc, this);
    }

    // Non-blocking shutdown stage (render thread): flushes pending GPU->CPU mappings, releases the
    // intermediate resolve texture, signals the encoder worker to finish, and unmaps any already-done
    // staging textures without stalling the render thread on FFmpeg flush / MP4 +faststart.
    void BeginShutDown(ID3D11DeviceContext * pDeviceContext)
    {
        if (pDeviceContext) {
            while (m_CurrentCpuTexture || m_CurrentCpuTexture2) {
                // Make sure we process the texture from the last roundtrip and the current pass if possible (if there are any):
                OnAfterGpuPresent(pDeviceContext);
            }
        }

        {
            std::unique_lock<std::mutex> lock(m_ProcessingThreadMutex);
            if (m_ShutDown) return; // do not shutdown twice
            m_ShutDown = true;
            m_ProcessingThreadCv.notify_one();
        }

        if (m_CurrentCpuTexture2) {
            // remove lingering unused / not mapped CPU texture from last roundtrip.
            delete m_CurrentCpuTexture2;
            m_CurrentCpuTexture2 = nullptr;
            {
                std::unique_lock<std::mutex> lock(m_DoneTexturesMutex);
                m_NumCpuTextures--;
            }
        }

        if (m_CurrentCpuTexture) {
            // remove lingering unused / not mapped CPU texture from current roundtrip.
            delete m_CurrentCpuTexture;
            m_CurrentCpuTexture = nullptr;
            {
                std::unique_lock<std::mutex> lock(m_DoneTexturesMutex);
                m_NumCpuTextures--;
            }
        }

        ReleaseIntermediate();
        DrainDoneTextures(pDeviceContext);
    }

    // Non-blocking poll (render thread, After_Present): unmaps/frees returned staging textures and
    // returns true once the worker thread has finished closing the output stream (join is 0 ms).
    bool TryReap(ID3D11DeviceContext * pDeviceContext)
    {
        DrainDoneTextures(pDeviceContext);
        if (!m_ThreadDone.load(std::memory_order_acquire))
            return false;
        DrainDoneTextures(pDeviceContext);
        {
            std::unique_lock<std::mutex> lock(m_DoneTexturesMutex);
            if (m_NumCpuTextures != 0)
                return false;
        }
        if (m_ProcessingThread.joinable())
            m_ProcessingThread.join();
        return true;
    }

    void ShutDown(ID3D11DeviceContext * pDeviceContext)
    {
        BeginShutDown(pDeviceContext);
        if (m_ProcessingThread.joinable())
            m_ProcessingThread.join();

        // Wait for all textures to finish / return.
        {
            std::unique_lock<std::mutex> lock(m_DoneTexturesMutex);
            m_DoneTexturesCv.wait(lock, [this]{ return m_NumCpuTextures == m_CpuTexturesDone.size(); });
        }

        DrainDoneTextures(pDeviceContext);
    }

    ~CAfxCapture() {
        ShutDown(nullptr);
    }

    void OnBeforeGpuPresent(ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture, float depthScale, float depthOfs) {
        if(nullptr == m_CurrentCpuTexture) {            
            ID3D11Device * pDevice = nullptr;
            pDeviceContext->GetDevice(&pDevice);
            if(pDevice) {
                std::unique_lock<std::mutex> lock(m_DoneTexturesMutex);
                if(3 <= m_NumCpuTextures) {
                    // rate limit to prevent drowning in own produce.
                    m_DoneTexturesCv.wait(lock,[this]{return !m_CpuTexturesDone.empty();});
                    m_CurrentCpuTexture = m_CpuTexturesDone.front();
                    m_CpuTexturesDone.pop();
                }
                else if(!m_CpuTexturesDone.empty()) {
                    m_CurrentCpuTexture = m_CpuTexturesDone.front();
                    m_CpuTexturesDone.pop();
                }
                if(nullptr == m_CurrentCpuTexture) {
                    m_NumCpuTextures++;
                    lock.unlock();
                    m_CurrentCpuTexture = new CAfxCpuTexture(this,pDevice); // new
                }
                else {
                    lock.unlock();
                    m_CurrentCpuTexture->CpuEndAccess(pDeviceContext); // re-use
                }                
            }
            pDevice->Release();
        }
        m_CurrentCpuTexture->GpuCopyResource(pDeviceContext, pTexture, depthScale, depthOfs);
    }

    void OnAfterGpuPresent(ID3D11DeviceContext * pDeviceContext) {
        // This trickery is intentional,  thos roundtrip prevents blocking unnecessarily.
        if(m_CurrentCpuTexture2) {
            if(m_CurrentCpuTexture2->CpuBeginAccess(pDeviceContext)) {
                StartProcess(m_CurrentCpuTexture2);
                m_CurrentCpuTexture2 = nullptr;
            } else {
                StartProcess(nullptr);
                delete m_CurrentCpuTexture2;
                m_CurrentCpuTexture2 = nullptr;
                {
                    std::unique_lock<std::mutex> lock(m_DoneTexturesMutex);
                    if (m_NumCpuTextures > 0) m_NumCpuTextures--;
                }
            }
        }
        if(m_CurrentCpuTexture){
            m_CurrentCpuTexture2 = m_CurrentCpuTexture;
            m_CurrentCpuTexture = nullptr;
        }
    }

private:

    class CAfxCpuTexture
    : public advancedfx::IImageBufferThreadSafe
    {
    public:
        virtual void advancedfx::IImageBufferThreadSafe::AddRef() override {
           m_RefCount++;
        }

        virtual void advancedfx::IImageBufferThreadSafe::Release() override {
            if(1 == std::atomic_fetch_sub_explicit(&m_RefCount, 1, std::memory_order_relaxed)) {
                m_pCapture->ReturnCpuTexture(this);
            }
        }

        virtual const advancedfx::CImageFormat * GetImageBufferFormat() const {
            return &m_ImageFormat;
        }

        virtual const void * GetImageBufferData() const {
            return m_MappedResource.pData;
        }

        CAfxCpuTexture(CAfxCapture * pCapture, ID3D11Device * pDevice)
        : m_pCapture(pCapture)
        , m_pDevice(pDevice)
        {
            m_pDevice->AddRef();
            m_MappedResource.pData = nullptr;
        }

        ~CAfxCpuTexture() {
            if(m_pCpuTexture) {
                m_pCpuTexture->Release();
            }
            m_pDevice->Release();
        }

        void GpuCopyResource(ID3D11DeviceContext * pContext, ID3D11Texture2D * pTexture, float depthScale, float depthOffset) {
            m_DepthScale = depthScale;
            m_DepthOfs = depthOffset;
            if(m_pCpuTexture == nullptr && pTexture) {
                D3D11_TEXTURE2D_DESC desc;
                pTexture->GetDesc(&desc);
                bool bMultiSampled = 1 < desc.SampleDesc.Count;
                desc.BindFlags = 0;
                desc.MiscFlags = 0;
                desc.MipLevels = 1;
                desc.SampleDesc.Count = 1;
                desc.SampleDesc.Quality = 0;
                advancedfx::ImageFormat format = advancedfx::ImageFormat::Unknown;
                switch(desc.Format) {
                case DXGI_FORMAT_R32_FLOAT:
                    format = advancedfx::ImageFormat::ZFloat;
                    desc.Format = DXGI_FORMAT_R32_FLOAT;
                    break;
                case DXGI_FORMAT_R8G8B8A8_TYPELESS:
                case DXGI_FORMAT_R8G8B8A8_UNORM:
                case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                case DXGI_FORMAT_R8G8B8A8_UINT:
                case DXGI_FORMAT_R8G8B8A8_SNORM:
                case DXGI_FORMAT_R8G8B8A8_SINT:
                format = advancedfx::ImageFormat::RGBA;
                desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                break;
                default:
                    advancedfx::Warning("AFXERROR: GpuCopyResource - unspported DXGI_FORMAT: %i\n",desc.Format);
                }
                if(bMultiSampled) {
                    desc.Usage = D3D11_USAGE_DEFAULT;
                    desc.CPUAccessFlags = 0;
                    m_pCapture->AquireIntermediate(m_pDevice, desc);
                    m_pIntermediateTexture = m_pCapture->m_pIntermediateSurface;
                }
                desc.Usage = D3D11_USAGE_STAGING;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                m_ImageFormat = advancedfx::CImageFormat(format, desc.Width, desc.Height);
                m_Format = desc.Format;
                m_pDevice->CreateTexture2D(&desc, nullptr, &m_pCpuTexture);
            }

            if(m_pCpuTexture && pTexture) {
                if(m_pIntermediateTexture) {
                    pContext->ResolveSubresource(m_pIntermediateTexture, 0, pTexture, 0, m_Format);
                    pContext->CopyResource(m_pCpuTexture, m_pIntermediateTexture);
                } else {
                    pContext->CopyResource(m_pCpuTexture, pTexture);
                }
            }
        }

        advancedfx::IImageBufferThreadSafe * CpuBeginAccess(ID3D11DeviceContext * pContext) {
            m_MappedResource.pData = nullptr;
            if(m_pCpuTexture) {
                if(SUCCEEDED(pContext->Map(m_pCpuTexture, 0, D3D11_MAP_READ , 0, &m_MappedResource))) {
                    m_ImageFormat = advancedfx::CImageFormat(m_ImageFormat.Format, m_ImageFormat.Width, m_ImageFormat.Height, m_MappedResource.RowPitch);
                    return this;
                }
            }
            return nullptr;
        }

        void CpuEndAccess(ID3D11DeviceContext * pContext) {        
            if(m_MappedResource.pData) {
                pContext->Unmap(m_pCpuTexture, 0);    
                m_MappedResource.pData = nullptr;        
            }
        }

        float GetDepthScale() {
            return m_DepthScale;
        }

        float GetDepthOffset() {
            return m_DepthOfs;
        }

        ID3D11Device* Device() const {
            return m_pDevice;
        }

    protected:

    private:
        ID3D11Device * m_pDevice;
        ID3D11Texture2D * m_pCpuTexture = nullptr;
        ID3D11Texture2D * m_pIntermediateTexture = nullptr;
        DXGI_FORMAT m_Format = DXGI_FORMAT_UNKNOWN;
        advancedfx::CImageFormat m_ImageFormat;
        D3D11_MAPPED_SUBRESOURCE m_MappedResource;
        float m_DepthScale = 1.0f;
        float m_DepthOfs = 0.0f;
        CAfxCapture * m_pCapture;
        std::atomic_int m_RefCount = 0;
    };

    void StartProcess(CAfxCpuTexture * pCpuTexture) {
        std::unique_lock<std::mutex> lock(m_ProcessingThreadMutex);
        m_CpuTexturesTodo.emplace(pCpuTexture);
        m_ProcessingThreadCv.notify_one();
    }

    void ReturnCpuTexture(CAfxCpuTexture * pCpuTexture) {
        std::unique_lock<std::mutex> lock(m_DoneTexturesMutex);
        m_CpuTexturesDone.emplace(pCpuTexture);
        m_DoneTexturesCv.notify_one();
    }

    void DrainDoneTextures(ID3D11DeviceContext * pDeviceContext) {
        std::queue<CAfxCpuTexture *> ready;
        {
            std::unique_lock<std::mutex> lock(m_DoneTexturesMutex);
            if (m_CpuTexturesDone.empty()) return;
            ready.swap(m_CpuTexturesDone);
            m_NumCpuTextures -= ready.size();
        }
        ID3D11Device* ctxDevice = nullptr;
        if (pDeviceContext) pDeviceContext->GetDevice(&ctxDevice);
        while (!ready.empty()) {
            CAfxCpuTexture * pTexture = ready.front();
            ready.pop();
            if (pDeviceContext && ctxDevice && ctxDevice == pTexture->Device())
                pTexture->CpuEndAccess(pDeviceContext);
            delete pTexture;
        }
        if (ctxDevice) ctxDevice->Release();
    }

    CAfxCpuTexture * m_CurrentCpuTexture = nullptr;
    CAfxCpuTexture * m_CurrentCpuTexture2 = nullptr;

    class advancedfx::COutVideoStreamCreator* m_pOutVideoStreamCreator;
	advancedfx::TIOutVideoStream<true>* m_OutVideoStream = nullptr;

    CaptureType_e m_CaptureType;

	std::mutex m_ProcessingThreadMutex;
	std::condition_variable m_ProcessingThreadCv;
	std::thread m_ProcessingThread;
	bool m_ShutDown = false;
	std::atomic<bool> m_ThreadDone{false};

    std::queue<CAfxCpuTexture *> m_CpuTexturesTodo;

    std::mutex m_DoneTexturesMutex;
    std::condition_variable m_DoneTexturesCv;
    size_t m_NumCpuTextures = 0;
    std::queue<CAfxCpuTexture *> m_CpuTexturesDone;

    struct D3d11Texture2DDescCmp
	{
        bool operator()(const D3D11_TEXTURE2D_DESC& lhs, const D3D11_TEXTURE2D_DESC& rhs) const {
            return LessThan(lhs,rhs);
        }

    	static bool LessThan(const D3D11_TEXTURE2D_DESC& lhs, const D3D11_TEXTURE2D_DESC& rhs)
    	{
			int cmp = (int32_t)lhs.Width - (int32_t)rhs.Width;
			if(cmp) return cmp < 0;

			cmp = (int32_t)lhs.Height - (int32_t)rhs.Height;
			if(cmp) return cmp < 0;

			cmp = (int32_t)lhs.MipLevels - (int32_t)rhs.MipLevels;
			if(cmp) return cmp < 0;

            cmp = (int32_t)lhs.ArraySize - (int32_t)rhs.ArraySize;
			if(cmp) return cmp < 0;

            cmp = (int32_t)lhs.Format - (int32_t)rhs.Format;
			if(cmp) return cmp < 0;

            cmp = (int32_t)lhs.SampleDesc.Count - (int32_t)rhs.SampleDesc.Count;
			if(cmp) return cmp < 0;

            cmp = (int32_t)lhs.SampleDesc.Quality - (int32_t)rhs.SampleDesc.Quality;
			if(cmp) return cmp < 0;

            cmp = (int32_t)lhs.Usage - (int32_t)rhs.Usage;
			if(cmp) return cmp < 0;

            cmp = (int32_t)lhs.BindFlags - (int32_t)rhs.BindFlags;
			if(cmp) return cmp < 0;

            cmp = (int32_t)lhs.CPUAccessFlags - (int32_t)rhs.CPUAccessFlags;
			if(cmp) return cmp < 0;

            cmp = (int32_t)lhs.MiscFlags - (int32_t)rhs.MiscFlags;
			if(cmp) return cmp < 0;

			return false; // equal
    	}
	};    

    struct IntermediateSurfacesState {
        std::mutex mutex;
        std::map<D3D11_TEXTURE2D_DESC, std::pair<size_t, ID3D11Texture2D *>, D3d11Texture2DDescCmp> map;
    };

    // Heap-allocated so ~CRenderCommands() FinalizeReliable teardown never touches destroyed statics.
    static IntermediateSurfacesState& IntermediateSurfaces() {
        static IntermediateSurfacesState* s = new IntermediateSurfacesState();
        return *s;
    }

    D3D11_TEXTURE2D_DESC m_SurfaceDesc;
    ID3D11Texture2D * m_pIntermediateSurface = nullptr;

    bool AquireIntermediate(ID3D11Device * pDevice, const D3D11_TEXTURE2D_DESC & desc) {
		if (m_pIntermediateSurface) {
            if (!D3d11Texture2DDescCmp::LessThan(m_SurfaceDesc, desc)
                && !D3d11Texture2DDescCmp::LessThan(desc, m_SurfaceDesc))
                return true;
            // surface changed, need to re-aquire.
            ReleaseIntermediate();
        }

        m_SurfaceDesc = desc;
        auto& surfaces = IntermediateSurfaces();
        std::lock_guard<std::mutex> lock(surfaces.mutex);
		auto it = surfaces.map.find(m_SurfaceDesc);
		if(it != surfaces.map.end()) {
			// we can reuse existing one.
			auto & pair = it->second;
			auto & cnt = std::get<0>(pair);
			cnt++;
			m_pIntermediateSurface = std::get<1>(pair);
			return true;
		} else {
			// need to try to create new one.
            pDevice->CreateTexture2D(&desc, nullptr, &m_pIntermediateSurface);
			if(m_pIntermediateSurface) {
				surfaces.map.emplace(std::piecewise_construct, std::forward_as_tuple(m_SurfaceDesc), std::forward_as_tuple(1,m_pIntermediateSurface));
				return true;
			}
		}
		return false;
	}

	void ReleaseIntermediate() {
		if (m_pIntermediateSurface) {
            auto& surfaces = IntermediateSurfaces();
            std::lock_guard<std::mutex> lock(surfaces.mutex);
			auto it = surfaces.map.find(m_SurfaceDesc);
            if (it != surfaces.map.end()) {
			    auto & pair = it->second;
			    auto & cnt = std::get<0>(pair);
			    if(1 == cnt) {
				    // we are the last usage, remove.
				    surfaces.map.erase(it);
				    m_pIntermediateSurface->Release();
			    } else {
				    cnt--;
			    }
            }
			m_pIntermediateSurface = nullptr;
		}
	}

	void ProcessingThreadFunc() {
		advancedfx::FfmpegErrorTail_Clear();
		std::unique_lock<std::mutex> lock(m_ProcessingThreadMutex);
		while (!m_ShutDown || !m_CpuTexturesTodo.empty()) {
			if (!m_CpuTexturesTodo.empty()) {
                auto pTexture = m_CpuTexturesTodo.front();
                m_CpuTexturesTodo.pop();
    			lock.unlock();
                if(pTexture) {
                    pTexture->AddRef();

                    advancedfx::IImageBufferThreadSafe* buffer = pTexture;

                    switch(buffer->GetImageBufferFormat()->Format) {
                    case advancedfx::ImageFormat::ZFloat:
                        buffer = advancedfx::ImageTransformer::DepthF(g_pThreadPool, g_pImageBufferPoolThreadSafe, buffer, pTexture->GetDepthScale(), pTexture->GetDepthOffset());
                        break;
                    case advancedfx::ImageFormat::RGBA:
                        switch(m_CaptureType) {
                        case CaptureType_Rgba:
                            buffer = advancedfx::ImageTransformer::RgbaToBgra(g_pThreadPool,g_pImageBufferPoolThreadSafe,buffer);
                            break;
                        case CaptureType_Depth24:
                            {
                                buffer = advancedfx::ImageTransformer::RgbaToBgr(g_pThreadPool,g_pImageBufferPoolThreadSafe,buffer);
                                advancedfx::IImageBufferThreadSafe* buffer2 = advancedfx::ImageTransformer::Depth24(g_pThreadPool, g_pImageBufferPoolThreadSafe, buffer, pTexture->GetDepthScale(), pTexture->GetDepthOffset());
                                if(buffer) buffer->Release();
                                buffer = buffer2;
                            }
                            break;
                        default:
                            buffer = advancedfx::ImageTransformer::RgbaToBgr(g_pThreadPool,g_pImageBufferPoolThreadSafe,buffer);
                            break;
                        }
                        break;
                    default:
                        buffer->AddRef();
                        break;
                    }

                    pTexture->Release();
                    
                    if (buffer) {
                        if (m_OutVideoStream == nullptr) {
                            m_OutVideoStream = m_pOutVideoStreamCreator->CreateOutVideoStream(*buffer->GetImageBufferFormat());
                            if (nullptr == m_OutVideoStream)
                            {
								AfxNoteWriterFailure("a stream's output could not be opened");
                                advancedfx::Warning("AFXERROR: Failed to create image stream for screen recording.\n");
                            }
                        }
                        if (nullptr != m_OutVideoStream && !m_OutVideoStream->SupplyImageBuffer(this, buffer))
                        {
							AfxNoteWriterFailure("a stream could not write a frame (its encoder did not start or stopped)");
                            advancedfx::Warning("AFXERROR: Failed writing image for screen recording.\n");
                        }
                        buffer->Release();
                        buffer = nullptr; 
                    }                    
                }

				lock.lock();
			} else {
				m_ProcessingThreadCv.wait(lock);
			}		
        }
        if(m_OutVideoStream) m_OutVideoStream->Release();
        m_pOutVideoStreamCreator->Release();
        m_ThreadDone.store(true, std::memory_order_release);
	}
};

namespace {
struct RetiringCapturesState {
    std::mutex reapMutex; // lock order: reapMutex -> mutex
    std::mutex mutex;
    std::vector<CAfxCapture*> list;
};

// Heap-allocated so ~CRenderCommands() FinalizeReliable callbacks can never touch a destroyed
// static mutex/vector during DLL teardown.
RetiringCapturesState& RetiringCaptures() {
    static RetiringCapturesState* s = new RetiringCapturesState();
    return *s;
}

std::atomic<bool> g_HasRetiringCaptures{false};
std::atomic<int> g_PendingCaptureRetirements{0};
std::atomic<bool> g_AfxStreamsShutDown{false};

void ScheduleCaptureRetirement(CAfxCapture* capture) {
    if (!capture) return;
    g_PendingCaptureRetirements.fetch_add(1, std::memory_order_release);
    auto retired = std::make_shared<std::atomic<bool>>(false);
    auto& pRenderPassCommands = g_RenderCommands.EngineThread_GetCommands();
    pRenderPassCommands.AfterPresentOrContextLossReliable.Push([capture, retired](ID3D11DeviceContext* pDeviceContext) {
        if (!retired->exchange(true, std::memory_order_acq_rel)) {
            if (g_AfxStreamsShutDown.load(std::memory_order_acquire)) {
                capture->ShutDown(pDeviceContext);
                delete capture;
                g_PendingCaptureRetirements.fetch_sub(1, std::memory_order_acq_rel);
                return;
            }
            capture->BeginShutDown(pDeviceContext);
            if (capture->TryReap(pDeviceContext)) {
                delete capture;
                g_PendingCaptureRetirements.fetch_sub(1, std::memory_order_acq_rel);
                return;
            }
            auto& state = RetiringCaptures();
            std::lock_guard<std::mutex> lock(state.mutex);
            state.list.push_back(capture);
            g_HasRetiringCaptures.store(true, std::memory_order_release);
        }
    });
    pRenderPassCommands.FinalizeReliable.Push([capture, retired]() {
        if (!retired->exchange(true, std::memory_order_acq_rel)) {
            if (g_AfxStreamsShutDown.load(std::memory_order_acquire)) {
                capture->ShutDown(nullptr);
                delete capture;
                g_PendingCaptureRetirements.fetch_sub(1, std::memory_order_acq_rel);
                return;
            }
            capture->BeginShutDown(nullptr);
            if (capture->TryReap(nullptr)) {
                delete capture;
                g_PendingCaptureRetirements.fetch_sub(1, std::memory_order_acq_rel);
                return;
            }
            auto& state = RetiringCaptures();
            std::lock_guard<std::mutex> lock(state.mutex);
            state.list.push_back(capture);
            g_HasRetiringCaptures.store(true, std::memory_order_release);
        }
    });
}

void ReapRetiringCaptures(ID3D11DeviceContext* pDeviceContext, bool blocking) {
    if (!blocking && !g_HasRetiringCaptures.load(std::memory_order_acquire)) return;
    auto& state = RetiringCaptures();
    std::unique_lock<std::mutex> reapLock(state.reapMutex, std::defer_lock);
    if (blocking) {
        reapLock.lock();
    } else if (!reapLock.try_lock()) {
        return;
    }
    std::vector<CAfxCapture*> list;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        list.swap(state.list);
    }
    std::vector<CAfxCapture*> remaining;
    for (CAfxCapture* capture : list) {
        if (blocking) {
            capture->ShutDown(pDeviceContext);
            delete capture;
            g_PendingCaptureRetirements.fetch_sub(1, std::memory_order_acq_rel);
        } else if (capture->TryReap(pDeviceContext)) {
            delete capture;
            g_PendingCaptureRetirements.fetch_sub(1, std::memory_order_acq_rel);
        } else {
            remaining.push_back(capture);
        }
    }
    std::lock_guard<std::mutex> lock(state.mutex);
    if (!remaining.empty())
        state.list.insert(state.list.end(), remaining.begin(), remaining.end());
    g_HasRetiringCaptures.store(!state.list.empty(), std::memory_order_release);
}
} // namespace

D3D11_VIEWPORT g_ViewPort;
// The depth slice of this frame's world pass (IsWorldDepthBand); 0 until one was set. Render thread.
static float g_worldBandMax = 0.f;

class CProjectionMatrix {
public:
    CProjectionMatrix() {
        m_ProjectionMatrix.m[0][0] = 1; m_ProjectionMatrix.m[0][1] = 0; m_ProjectionMatrix.m[0][2] = 0; m_ProjectionMatrix.m[0][3] = 0;
        m_ProjectionMatrix.m[1][0] = 0; m_ProjectionMatrix.m[1][1] = 1; m_ProjectionMatrix.m[1][2] = 0; m_ProjectionMatrix.m[1][3] = 0;
        m_ProjectionMatrix.m[2][0] = 0; m_ProjectionMatrix.m[2][1] = 0; m_ProjectionMatrix.m[2][2] = 1; m_ProjectionMatrix.m[2][3] = 0;
        m_ProjectionMatrix.m[3][0] = 0; m_ProjectionMatrix.m[3][1] = 0; m_ProjectionMatrix.m[3][2] = 0; m_ProjectionMatrix.m[3][3] = 1;
    }

    void Get(SOURCESDK::VMatrix & projectionMatrix) {
        memcpy(projectionMatrix.m, m_ProjectionMatrix.m, sizeof(projectionMatrix.m));
    }

    void Set(const SOURCESDK::VMatrix & projectionMatrix) {
        memcpy(m_ProjectionMatrix.m, projectionMatrix.m, sizeof(m_ProjectionMatrix.m));
    }

private:
    SOURCESDK::VMatrix m_ProjectionMatrix;
} g_EngineThread_ProjectionMatrix,g_RenderThread_ProjectionMatrix;

// Filmmaker multipass: Players Only background match tolerance (see AfxStreams_SetPassKeyTolerance).
float g_PassKeyTolerance = 0.25f;
// Diagnostic: depth passes write the raw depth sample instead of distance (render pass depthdebug).
bool g_PassDepthDebug = false;

// Filmmaker multipass: the render key (Filmmaker::RenderKey) of the recorded render being built
// and drawn right now, -1 outside one. Set on the engine thread when a render begins, BEFORE its
// scene update, and cleared only after the render has been WAITED for (RenderServiceHooks waits
// for each render before ending it), so every scene draw, clear and D3D draw of that render --
// whichever thread issues it -- sees exactly its own key. The render-thread queues were measured to
// land late relative to a pass's draws and the in-stream ordinal a render behind (2026-09-26: the
// Players render drew with World Only's player drop), so neither decides isolation.
std::atomic<int> g_CurrentPassRenderKey{-1};

typedef void (STDMETHODCALLTYPE * OMSetBlendState_t)(  ID3D11DeviceContext * This,
    /* [annotation] */ 
    _In_opt_  ID3D11BlendState *pBlendState,
    /* [annotation] */ 
    _In_opt_  const FLOAT BlendFactor[ 4 ],
    /* [annotation] */ 
    _In_  UINT SampleMask);

OMSetBlendState_t g_Old_OMSetBlendState = nullptr;

typedef void (STDMETHODCALLTYPE * OMSetDepthStencilState_t)(  ID3D11DeviceContext * This, 
    /* [annotation] */ 
    _In_opt_  ID3D11DepthStencilState *pDepthStencilState,
    /* [annotation] */ 
    _In_  UINT StencilRef);

OMSetDepthStencilState_t g_Old_OMSetDepthStencilState = nullptr;

struct CNoDrawBlendState {
public:
  void OnTargetBegin(ID3D11Device * pDevice) {
        if(pDevice) {
            D3D11_DEPTH_STENCIL_DESC dsDesc {
                FALSE, // DepthEnable;
                D3D11_DEPTH_WRITE_MASK_ZERO, // DepthWriteMask;
                D3D11_COMPARISON_ALWAYS, // DepthFunc;
                FALSE, // StencilEnable;
                0, // StencilReadMask;
                0, // StencilWriteMask;
                {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS}, //FrontFace;
                {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS} // BackFace;
            };
            pDevice->CreateDepthStencilState(&dsDesc, &m_DsState);

            D3D11_BLEND_DESC blendDesc{
                FALSE, // AlphaToCoverageEnable
                FALSE, // IndependentBlendEnable
                // D3D11_RENDER_TARGET_BLEND_DESC
                {
                    {
                        FALSE, // BlendEnable
                        D3D11_BLEND_ZERO, // SrcBlend,
                        D3D11_BLEND_ONE, // DstBlend
                        D3D11_BLEND_OP_ADD, // BlendOp
                        D3D11_BLEND_ZERO, // SrcBlendAlpha,
                        D3D11_BLEND_ONE, // DestBlendAlpha
                        D3D11_BLEND_OP_ADD, // BlendOpAlpha
                        0 // RenderTargetWriteMask
                    }
                    , { FALSE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 0}
                    , { FALSE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 0}
                    , { FALSE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 0}
                    , { FALSE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 0}
                    , { FALSE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 0}
                    , { FALSE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 0}
                    , { FALSE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 0}
                }
            };
            pDevice->CreateBlendState(&blendDesc, &m_BlendState);
        }
    }

    void OnTargetEnd() {
        if (m_DsState) {
            m_DsState->Release();
            m_DsState = nullptr;
        }
        if (m_OrgDsState) {
            m_OrgDsState->Release();
            m_OrgDsState = nullptr;
        }
        if (m_BlendState) {
            m_BlendState->Release();
            m_BlendState = nullptr;
        }
        if(m_OrgBlendState) {
            m_OrgBlendState->Release();
            m_OrgBlendState = nullptr;
        }
        m_BlockColor = false;
        m_BlockDepth = false;
    }

    void Block(ID3D11DeviceContext * pContext, bool bColor, bool bDepth){
        if(bDepth) BlockDepth(pContext); else UnblockDepth(pContext);
        if(bColor) BlockColor(pContext); else UnblockColor(pContext);
    }

    bool OnOMSetBlendState(ID3D11DeviceContext * pContext,
    /* [annotation] */ 
    _In_opt_  ID3D11BlendState *pBlendState,
    /* [annotation] */ 
    _In_opt_  const FLOAT BlendFactor[ 4 ],
    /* [annotation] */ 
    _In_  UINT SampleMask) {
        if(!m_BlockColor) return true;

        if(pBlendState) {
            pBlendState->AddRef();
        }
        if(m_OrgBlendState) {
            m_OrgBlendState->Release();
            m_OrgBlendState = nullptr;
        }
        m_OrgBlendState = pBlendState;
        if(BlendFactor) {
            m_OrgBlendFactor[0] = BlendFactor[0];
            m_OrgBlendFactor[1] = BlendFactor[1];
            m_OrgBlendFactor[2] = BlendFactor[2];
            m_OrgBlendFactor[3] = BlendFactor[3];
        } else {
            m_OrgBlendFactor[0] = 1;
            m_OrgBlendFactor[1] = 1;
            m_OrgBlendFactor[2] = 1;
            m_OrgBlendFactor[3] = 1;
        }
        m_OrgSampleMask = SampleMask;

        g_Old_OMSetBlendState(pContext, m_BlendState,nullptr,m_OrgSampleMask);

        return false;
    }

    bool OnOMSetDepthStencilState(  ID3D11DeviceContext * pContext, 
    /* [annotation] */ 
    _In_opt_  ID3D11DepthStencilState *pDepthStencilState,
    /* [annotation] */ 
    _In_  UINT StencilRef) {
        if(!m_BlockDepth) return true;

        if(pDepthStencilState) {
            pDepthStencilState->AddRef();
        }
        if(m_OrgDsState) {
            m_OrgDsState->Release();
            m_OrgDsState = nullptr;
        }
        m_OrgDsState = pDepthStencilState;
        m_OrgStencilRef = StencilRef;
        
        return false;
    }

private:
    bool m_BlockColor = false;
    bool m_BlockDepth = false;
    ID3D11DepthStencilState* m_DsState = nullptr;
    ID3D11DepthStencilState* m_OrgDsState = nullptr;
    ID3D11BlendState* m_BlendState = nullptr;
    FLOAT m_OrgBlendFactor[4]={1,1,1,1};
    ID3D11BlendState* m_OrgBlendState = nullptr;
    UINT m_OrgSampleMask;
    UINT m_OrgStencilRef;

    void BlockColor(ID3D11DeviceContext * pContext){
        if(m_BlockColor || nullptr == g_Old_OMSetBlendState) return;
        m_BlockColor = true;

        pContext->OMGetBlendState(&m_OrgBlendState,m_OrgBlendFactor,&m_OrgSampleMask);
        g_Old_OMSetBlendState(pContext, m_BlendState,nullptr,m_OrgSampleMask);
    }

    void UnblockColor(ID3D11DeviceContext * pContext) {
        if(!m_BlockColor) return;
        m_BlockColor = false;

        g_Old_OMSetBlendState(pContext, m_OrgBlendState,m_OrgBlendFactor,m_OrgSampleMask);
        if(m_OrgBlendState) {
            m_OrgBlendState->Release();
            m_OrgBlendState = nullptr;
        }
    }

    void BlockDepth(ID3D11DeviceContext * pContext){
        if(m_BlockDepth || nullptr == g_Old_OMSetDepthStencilState) return;
        m_BlockDepth = true;
        
        pContext->OMGetDepthStencilState(&m_OrgDsState, &m_OrgStencilRef);
        g_Old_OMSetDepthStencilState(pContext, m_DsState, 0);
    }

    void UnblockDepth(ID3D11DeviceContext * pContext) {
        if(!m_BlockDepth) return;
        m_BlockDepth = false;

        g_Old_OMSetDepthStencilState(pContext, m_OrgDsState,m_OrgStencilRef);
        if(m_OrgDsState) {
            m_OrgDsState->Release();
            m_OrgDsState = nullptr;
        }
    }
} g_NoDraw;

class CDepthCompositor {
public:
    enum DepthTextureType_e {
        DepthTextureType_R32F = 0,
        DepthTextureType_RGB = 1,
        DepthTextureTypeCount = 2
    };

    void OnTargetBegin(ID3D11Device * pDevice, ID3D11Texture2D * pTexture) {
        if(pDevice && pTexture) {
            pDevice->AddRef();    
            m_pDevice = pDevice;
            pTexture->GetDesc(&m_DeviceTextureDesc);
            m_HasSmokeDepth = false;
            for(int i=0;i<DepthTextureTypeCount;i++) m_HasNormalDepth[i] = false;

            m_pDevice->CreateDeferredContext(0, &m_DeviceContext);

            {
                D3D11_DEPTH_STENCIL_DESC depthStencilDesc{
                    FALSE, // DepthEnable;
                    D3D11_DEPTH_WRITE_MASK_ZERO, // DepthWriteMask
                    D3D11_COMPARISON_ALWAYS, // DepthFunc
                    FALSE, // StencilEnable
                    D3D11_DEFAULT_STENCIL_WRITE_MASK, // StencilReadMask
                    D3D11_DEFAULT_STENCIL_READ_MASK, // StencilWriteMask
                    { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS }, // FrontFace
                    { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS }, // BackFace
                };
                m_pDevice->CreateDepthStencilState(&depthStencilDesc, &m_DepthStencilState);
            }

            {
                D3D11_RASTERIZER_DESC rasterizerDesc{
                    D3D11_FILL_SOLID, // FillMode
                    D3D11_CULL_NONE, // CullMode
                    TRUE, // FrontCounterClockwise
                    0, // DepthBias
                    0, // DepthBiasClamp
                    0, // SlopeScaledDepthBias
                    FALSE, // DepthClipEnable
                    FALSE, // ScissorEnable
                    TRUE, // MultisampleEnable
                    FALSE // AntialiasedLineEnable	
                };

                m_pDevice->CreateRasterizerState(&rasterizerDesc, &m_RasterizerState);
            }

            {
                D3D11_BLEND_DESC blendDesc{
                    FALSE, // AlphaToCoverageEnable
                    FALSE, // IndependentBlendEnable
                    // D3D11_RENDER_TARGET_BLEND_DESC
                    {
                        {
                            FALSE, // BlendEnable
                            D3D11_BLEND_SRC_ALPHA, // SrcBlend,
                            D3D11_BLEND_INV_SRC_ALPHA, // DstBlend
                            D3D11_BLEND_OP_ADD, // BlendOp
                            D3D11_BLEND_SRC_ALPHA, // SrcBlendAlpha,
                            D3D11_BLEND_INV_SRC_ALPHA, // DestBlendAlpha
                            D3D11_BLEND_OP_ADD, // BlendOpAlpha
                            D3D11_COLOR_WRITE_ENABLE_ALL // RenderTargetWriteMask
                        }
                        , { FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL}
                        , { FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL}
                        , { FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL}
                        , { FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL}
                        , { FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL}
                        , { FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL}
                        , { FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL}
                    }
                };
                m_pDevice->CreateBlendState(&blendDesc, &m_BlendState);
            }

            {
                D3D11_BUFFER_DESC cbDesc;
                cbDesc.ByteWidth = sizeof(CS_CONSTANT_BUFFER);
                cbDesc.Usage = D3D11_USAGE_DYNAMIC;
                cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                cbDesc.MiscFlags = 0;
                cbDesc.StructureByteStride = 0;

                m_pDevice->CreateBuffer(
                    &cbDesc, NULL, &m_ConstantBuffer
                );
            }

            if(Vertex* pVertexData = (Vertex*)malloc(sizeof(Vertex) * 4))
            {
                pVertexData[0].xy.x = -1; pVertexData[0].xy.y = 1;
                pVertexData[1].xy.x = 1; pVertexData[1].xy.y = 1;
                pVertexData[2].xy.x = -1; pVertexData[2].xy.y= -1;
                pVertexData[3].xy.x = 1; pVertexData[3].xy.y = -1;

                D3D11_SUBRESOURCE_DATA subResourceData{
                    pVertexData,
                    sizeof(Vertex) * 4,
                    0
                };

                D3D11_BUFFER_DESC cbDesc;
                cbDesc.ByteWidth = 4 * sizeof(Vertex);
                cbDesc.Usage = D3D11_USAGE_IMMUTABLE;
                cbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
                cbDesc.CPUAccessFlags = 0;
                cbDesc.MiscFlags = 0;
                cbDesc.StructureByteStride = 0;

                if (!SUCCEEDED(m_pDevice->CreateBuffer(
                    &cbDesc, &subResourceData, &m_VertexBuffer
                ))) {
                    if (m_VertexBuffer) m_VertexBuffer->Release();
                    m_VertexBuffer = nullptr;
                }

                free(pVertexData);
            }

            {
                size_t size;
                void* so = LoadFromAcsShaderFileInMemory(L"afx_depth_vs_5_0.acs", ShaderCombo_afx_depth_vs_5_0::GetCombo(), size);
                if (so) {
                    Filmmaker::Render::ScopedOwnShaderCreation ownShaderScope;
                    m_pDevice->CreateVertexShader(so, size, NULL, &m_VertexShader);

                    D3D11_INPUT_ELEMENT_DESC inputDesc[1] = {
                        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                    };

                    m_pDevice->CreateInputLayout(inputDesc,1,so,size,&m_InputLayout);
                }
                if (so) free(so);
            }
        }
    }

    void OnTargetEnd() {
        if (m_VertexBuffer) {
            m_VertexBuffer->Release();
            m_VertexBuffer = nullptr;
        }

        if (m_VertexShader) {
            m_VertexShader->Release();
            m_VertexShader = nullptr;
        }
        
        if(m_InputLayout) {
            m_InputLayout->Release();
            m_InputLayout = nullptr;
        }

        while (!m_DepthShaderCombos.empty()) {
            auto it = m_DepthShaderCombos.begin();
            it->second->Release();
            m_DepthShaderCombos.erase(it);
        }

        if (m_BlendState) {
            m_BlendState->Release();
            m_BlendState = nullptr;
        }

        if (m_RasterizerState) {
            m_RasterizerState->Release();
            m_RasterizerState = nullptr;
        }

        if (m_DepthStencilState) {
            m_DepthStencilState->Release();
            m_DepthStencilState = nullptr;
        }

        if (m_ConstantBuffer) {
            m_ConstantBuffer->Release();
            m_ConstantBuffer = nullptr;
        }

        if (m_DeviceContext) {
            m_DeviceContext->Release();
            m_DeviceContext = nullptr;
        }

        ReleaseSizeTargets();

        if(m_pDevice) {
            m_pDevice->Release();
            m_pDevice = nullptr;
        }
    }

    // Backbuffer resize on the SAME device: drop only size-dependent depth targets while keeping
    // the deferred context, shaders, input layout and states intact.
    void OnResize(ID3D11Texture2D * pTexture) {
        if (pTexture) pTexture->GetDesc(&m_DeviceTextureDesc);
        ReleaseSizeTargets();
    }

    void ReleaseSizeTargets() {
        m_HasSmokeDepth = false;
        for (int i = 0; i < DepthTextureTypeCount; i++) m_HasNormalDepth[i] = false;
        m_IdleFrames = 0;

        if (m_pSmokeDepthTextureSrv) {
            m_pSmokeDepthTextureSrv->Release();
            m_pSmokeDepthTextureSrv = nullptr;
        }

        if (m_pSmokeDepthTexture) {
            m_pSmokeDepthTexture->Release();
            m_pSmokeDepthTexture = nullptr;
        }

        if (m_pNormalDepthTextureSrv) {
            m_pNormalDepthTextureSrv->Release();
            m_pNormalDepthTextureSrv = nullptr;
        }

        if (m_pNormalDepthTexture) {
            m_pNormalDepthTexture->Release();
            m_pNormalDepthTexture = nullptr;
        }
        for (int i = 0; i < DepthTextureTypeCount; i++) {
            if (m_pDepthTextureRtv[i]) {
                m_pDepthTextureRtv[i]->Release();
                m_pDepthTextureRtv[i] = nullptr;
            }
        }

        for (int i = 0; i < DepthTextureTypeCount; i++) {
            if (m_pDepthTexture[i]) {
                m_pDepthTexture[i]->Release();
                m_pDepthTexture[i] = nullptr;
            }
        }
    }

    void CaptureSmokeDepth(ID3D11DeviceContext * pContext, ID3D11DepthStencilView * pDepthStencilView) {
        if (!HasCoreDeps() || pContext == nullptr || pDepthStencilView == nullptr) return;

        D3D11_DEPTH_STENCIL_VIEW_DESC depthStencilViewDesc;
        pDepthStencilView->GetDesc(&depthStencilViewDesc);

        if(D3D11_DSV_DIMENSION_TEXTURE2D == depthStencilViewDesc.ViewDimension
            //|| D3D11_DSV_DIMENSION_TEXTURE2DMS == depthStencilViewDesc.ViewDimension // usally this is not the case for smoke buffer           
        ) {
            ID3D11Resource * pResource = nullptr;
            pDepthStencilView->GetResource(&pResource);
            if(pResource) {
                ID3D11Texture2D * pTexture = nullptr;
                pResource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&pTexture);
                if(pTexture) {
                    /*UINT dataSize = 0;
                    if (SUCCEEDED(pTexture->GetPrivateData(WKPDID_D3DDebugObjectName, &dataSize, nullptr))) {
                        isSmokeTexture = true;
                        if (0 < dataSize) {
                            if (char* debugName = (char*)malloc(dataSize + 1)) {
                                if (SUCCEEDED(pTexture->GetPrivateData(WKPDID_D3DDebugObjectName, &dataSize, debugName))) {
                                    debugName[dataSize] = 0;
                                    advancedfx::Message("AFXD3DDEBUG: %s\n", debugName);
                                }
                                free(debugName);
                            }
                        }
                    }*/

                    D3D11_TEXTURE2D_DESC smokeDepthTextureDesc;
                    pTexture->GetDesc(&smokeDepthTextureDesc);

                    if (nullptr != m_pSmokeDepthTexture) {
                        // Check if the texture properties changed in a relevant way that needs updating.
                        if (m_SmokeDepthTextureDesc.Width != smokeDepthTextureDesc.Width
                            || m_SmokeDepthTextureDesc.Height != smokeDepthTextureDesc.Height
                            || m_SmokeDepthTextureDesc.MipLevels != smokeDepthTextureDesc.MipLevels
                            || m_SmokeDepthTextureDesc.Format != smokeDepthTextureDesc.Format
                            || m_SmokeDepthTextureDesc.SampleDesc.Count != smokeDepthTextureDesc.SampleDesc.Count
                            || m_SmokeDepthTextureDesc.SampleDesc.Quality != smokeDepthTextureDesc.SampleDesc.Quality
                            ) {
                            m_pSmokeDepthTexture->Release();
                            m_pSmokeDepthTexture = nullptr;
                        }
                    }

                    if (nullptr == m_pSmokeDepthTexture) {
                        m_SmokeDepthTextureDesc = smokeDepthTextureDesc; // Usally DXGI_FORMAT_R24G8_TYPELESS to expect here.
                        smokeDepthTextureDesc.Format = DXGI_FORMAT_R24G8_TYPELESS;
                        smokeDepthTextureDesc.Usage = D3D11_USAGE_DEFAULT;
                        smokeDepthTextureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                        smokeDepthTextureDesc.CPUAccessFlags = 0;
                        smokeDepthTextureDesc.MiscFlags = 0;
                        D3D11_SHADER_RESOURCE_VIEW_DESC srvbuffer_desc = {};
                        srvbuffer_desc.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
                        srvbuffer_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                        srvbuffer_desc.Texture2D.MipLevels = 1;
                        srvbuffer_desc.Texture2D.MostDetailedMip = 0;
                        m_pDevice->CreateTexture2D(&smokeDepthTextureDesc, nullptr, &m_pSmokeDepthTexture);
                        if (m_pSmokeDepthTexture) {
                            if (m_pSmokeDepthTextureSrv) {
                                m_pSmokeDepthTextureSrv->Release();
                                m_pSmokeDepthTextureSrv = nullptr;
                            }
                            m_pDevice->CreateShaderResourceView(m_pSmokeDepthTexture, &srvbuffer_desc, &m_pSmokeDepthTextureSrv);
                        }
                    }

                    if(m_pSmokeDepthTexture)
                    {
                        ID3D11RenderTargetView* pCurrentRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
                        ID3D11DepthStencilView* pCurrentDepthStencilView = nullptr;
                        pContext->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pCurrentRtvs, &pCurrentDepthStencilView);

                        const bool wasBound = (pCurrentDepthStencilView == pDepthStencilView);
                        if (wasBound) {
                            pContext->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pCurrentRtvs, nullptr);
                        }

                        pContext->CopyResource(m_pSmokeDepthTexture, pTexture);

                        if (wasBound) {
                            pContext->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pCurrentRtvs, pCurrentDepthStencilView);
                        }

                        for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
                            if (pCurrentRtvs[i]) pCurrentRtvs[i]->Release();
                        }
                        if (pCurrentDepthStencilView) pCurrentDepthStencilView->Release();

                        m_HasSmokeDepth = true;
                    }
                    
                    pTexture->Release();
                }

                pResource->Release();
            }
        }
    }

    void CaptureNormalDepth(ID3D11DeviceContext * pContext, ID3D11DepthStencilView * pDepthStencilView,
        bool compositeSmoke,
        DepthTextureType_e depthTextureType,
        ShaderCombo_afx_depth_ps_5_0::AFXDEPTHMODE_e afxDepthMode,
        ShaderCombo_afx_depth_ps_5_0::AFXD24_e afxD24,
        float &outZNear,
        float &outZFar
    ) {
        if (!HasCoreDeps() || pContext == nullptr || pDepthStencilView == nullptr) return;

        EnsureDepthTexture(depthTextureType);

        if(m_pDepthTexture[depthTextureType] == nullptr || m_pDepthTextureRtv[depthTextureType] == nullptr) return;

        D3D11_DEPTH_STENCIL_VIEW_DESC depthStencilViewDesc;
        pDepthStencilView->GetDesc(&depthStencilViewDesc);

        if (D3D11_DSV_DIMENSION_TEXTURE2D == depthStencilViewDesc.ViewDimension
            || D3D11_DSV_DIMENSION_TEXTURE2DMS == depthStencilViewDesc.ViewDimension    
            ) {
            ID3D11Resource* pResource = nullptr;
            pDepthStencilView->GetResource(&pResource);
            if (pResource) {
                ID3D11Texture2D* pTexture = nullptr;
                pResource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&pTexture);
                if (pTexture) {
                    D3D11_TEXTURE2D_DESC normalDepthTextureDesc;
                    pTexture->GetDesc(&normalDepthTextureDesc);

                    if (nullptr != m_pNormalDepthTexture) {
                        // Check if the texture properties changed in a relevant way that needs updating.
                        if (m_NormalDepthTextureDesc.Width != normalDepthTextureDesc.Width
                            || m_NormalDepthTextureDesc.Height != normalDepthTextureDesc.Height
                            || m_NormalDepthTextureDesc.MipLevels != normalDepthTextureDesc.MipLevels
                            || m_NormalDepthTextureDesc.Format != normalDepthTextureDesc.Format
                            || m_NormalDepthTextureDesc.SampleDesc.Count != normalDepthTextureDesc.SampleDesc.Count
                            || m_NormalDepthTextureDesc.SampleDesc.Quality != normalDepthTextureDesc.SampleDesc.Quality
                            ) {
                            m_pNormalDepthTexture->Release();
                            m_pNormalDepthTexture = nullptr;
                        }
                    }

                    if (nullptr == m_pNormalDepthTexture) {
                        m_NormalDepthTextureDesc = normalDepthTextureDesc; // Usally DXGI_FORMAT_R24G8_TYPELESS to expect here.
                        normalDepthTextureDesc.Format = DXGI_FORMAT_R24G8_TYPELESS;
                        normalDepthTextureDesc.Usage = D3D11_USAGE_DEFAULT;
                        normalDepthTextureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                        normalDepthTextureDesc.CPUAccessFlags = 0;
                        normalDepthTextureDesc.MiscFlags = 0;
                        D3D11_SHADER_RESOURCE_VIEW_DESC srvbuffer_desc = {};
                        srvbuffer_desc.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
                        srvbuffer_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS == depthStencilViewDesc.ViewDimension ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
                        srvbuffer_desc.Texture2D.MipLevels = normalDepthTextureDesc.MipLevels;
                        srvbuffer_desc.Texture2D.MostDetailedMip = 0;
                        m_pDevice->CreateTexture2D(&normalDepthTextureDesc, nullptr, &m_pNormalDepthTexture);
                        if (m_pNormalDepthTexture) {
                            if (m_pNormalDepthTextureSrv) {
                                m_pNormalDepthTextureSrv->Release();
                                m_pNormalDepthTextureSrv = nullptr;
                            }
                            m_pDevice->CreateShaderResourceView(m_pNormalDepthTexture, &srvbuffer_desc, &m_pNormalDepthTextureSrv);
                        }
                    }

                    if (m_pNormalDepthTexture)
                    {
                        UINT numViewPorts = 1;
                        pContext->RSGetViewports(&numViewPorts, &m_NormalViewPort);

                        ID3D11RenderTargetView* pCurrentRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
                        ID3D11DepthStencilView* pCurrentDepthStencilView = nullptr;
                        pContext->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pCurrentRtvs, &pCurrentDepthStencilView);

                        const bool wasBound = (pCurrentDepthStencilView == pDepthStencilView);
                        if (wasBound) {
                            pContext->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pCurrentRtvs, nullptr);
                        }

                        pContext->CopyResource(m_pNormalDepthTexture, pTexture);

                        if (wasBound) {
                            pContext->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pCurrentRtvs, pCurrentDepthStencilView);
                        }

                        for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
                            if (pCurrentRtvs[i]) pCurrentRtvs[i]->Release();
                        }
                        if (pCurrentDepthStencilView) pCurrentDepthStencilView->Release();
                    }

                    if (m_pDepthTextureRtv[depthTextureType] && m_pNormalDepthTextureSrv)
                    {
                        m_DeviceContext->OMSetRenderTargets(1, &m_pDepthTextureRtv[depthTextureType], nullptr);
                        m_DeviceContext->OMSetBlendState(m_BlendState, NULL, 0xffffffff);                        

                        m_DeviceContext->RSSetViewports(1, &m_NormalViewPort);

                        SOURCESDK::VMatrix projectionMatrix;
                        g_RenderThread_ProjectionMatrix.Get(projectionMatrix);

                        double M[4][4] = {
                            projectionMatrix.m[0][0], projectionMatrix.m[0][1], projectionMatrix.m[0][2],  projectionMatrix.m[0][3],
                            projectionMatrix.m[1][0], projectionMatrix.m[1][1], projectionMatrix.m[1][2],  projectionMatrix.m[1][3],
                            projectionMatrix.m[2][0], projectionMatrix.m[2][1], projectionMatrix.m[2][2],  projectionMatrix.m[2][3],
                            projectionMatrix.m[3][0], projectionMatrix.m[3][1], projectionMatrix.m[3][2],  projectionMatrix.m[3][3]
                        };

                        double b0[4] = { 1, 0, 0, 0 };
                        double b1[4] = { 0, 1, 0, 0 };
                        double b2[4] = { 0, 0, 1, 0 };
                        double b3[4] = { 0, 0, 0, 1 };

                        unsigned char P[4];
                        unsigned char Q[4];

                        double L[4][4];
                        double U[4][4];

                        FLOAT newMatrix[4][4];
                        FLOAT zNear = g_ViewPort.MinDepth;
                        FLOAT zFar = g_ViewPort.MaxDepth;
                        FLOAT zNormalNear = projectionMatrix.m[2][3] / projectionMatrix.m[2][2];
                        FLOAT zNormalFar = projectionMatrix.m[2][3] / (projectionMatrix.m[2][2] + 1);

                        if (LUdecomposition(M, P, Q, L, U))
                        {
                            double inv0[4] = { 1,0,0,0 };
                            double inv1[4] = { 0,1,0,0 };
                            double inv2[4] = { 0,0,1,0 };
                            double inv3[4] = { 0,0,0,1 };

                            SolveWithLU(L, U, P, Q, b0, inv0);
                            SolveWithLU(L, U, P, Q, b1, inv1);
                            SolveWithLU(L, U, P, Q, b2, inv2);
                            SolveWithLU(L, U, P, Q, b3, inv3);

                            // Transposed for DirectX:
                            newMatrix[0][0] = (FLOAT)inv0[0]; newMatrix[0][1] = (FLOAT)inv0[1]; newMatrix[0][2] = (FLOAT)inv0[2]; newMatrix[0][3] = (FLOAT)inv0[3];
                            newMatrix[1][0] = (FLOAT)inv1[0]; newMatrix[1][1] = (FLOAT)inv1[1]; newMatrix[1][2] = (FLOAT)inv1[2]; newMatrix[1][3] = (FLOAT)inv1[3];
                            newMatrix[2][0] = (FLOAT)inv2[0]; newMatrix[2][1] = (FLOAT)inv2[1]; newMatrix[2][2] = (FLOAT)inv2[2]; newMatrix[2][3] = (FLOAT)inv2[3];
                            newMatrix[3][0] = (FLOAT)inv3[0]; newMatrix[3][1] = (FLOAT)inv3[1]; newMatrix[3][2] = (FLOAT)inv3[2]; newMatrix[3][3] = (FLOAT)inv3[3];
                        }
                        else {
                            newMatrix[0][0] = 1; newMatrix[0][1] = 0; newMatrix[0][2] = 0; newMatrix[0][3] = 0;
                            newMatrix[1][0] = 0; newMatrix[1][1] = 1; newMatrix[1][2] = 0; newMatrix[1][3] = 0;
                            newMatrix[2][0] = 0; newMatrix[2][1] = 0; newMatrix[2][2] = 1; newMatrix[2][3] = 0;
                            newMatrix[3][0] = 0; newMatrix[3][1] = 0; newMatrix[3][2] = 0; newMatrix[3][3] = 1;
                        }

                        int skyBoxScale = 16;
                        FLOAT zSkyNear = 2.0f * skyBoxScale;
                        FLOAT zSkyFar = (float)(1.732050807569 * 2 * 16384 * skyBoxScale);

                        if(0.0f == outZNear && outZFar == outZNear) {
                            outZNear = zNormalNear;
                            outZFar = zNormalFar;
                        }

                        CS_CONSTANT_BUFFER constant_buffer = {
                            zNormalNear,
                            zNormalFar,
                            outZNear,
                            outZFar,
                            zNear,
                            zFar,
                            zSkyNear,
                            zSkyFar,
                            (int)g_ViewPort.Width,
                            (int)g_ViewPort.Height,
                            (int)m_DeviceTextureDesc.Width,
                            (int)m_DeviceTextureDesc.Height,
                            {
                                newMatrix[0][0], newMatrix[0][1], newMatrix[0][2], newMatrix[0][3],
                                newMatrix[1][0], newMatrix[1][1], newMatrix[1][2], newMatrix[1][3],
                                newMatrix[2][0], newMatrix[2][1], newMatrix[2][2], newMatrix[2][3],
                                newMatrix[3][0], newMatrix[3][1], newMatrix[3][2], newMatrix[3][3]
                            }
                        };
                        {
                            D3D11_MAPPED_SUBRESOURCE mappedResource;
                            if (SUCCEEDED(m_DeviceContext->Map(m_ConstantBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedResource))) {
                                memcpy(mappedResource.pData, &constant_buffer, sizeof(constant_buffer));
                                m_DeviceContext->Unmap(m_ConstantBuffer, 0);
                            }
                        }
                        m_DeviceContext->PSSetConstantBuffers(0, 1, &m_ConstantBuffer);

                        bool multisampled = 1 < m_NormalDepthTextureDesc.SampleDesc.Count;
                        compositeSmoke = compositeSmoke && m_HasSmokeDepth && m_pSmokeDepthTextureSrv;

                        int shaderCombo = ShaderCombo_afx_depth_ps_5_0::GetCombo(
                            multisampled ? ShaderCombo_afx_depth_ps_5_0::AFXMS_1 : ShaderCombo_afx_depth_ps_5_0::AFXMS_0,
                            compositeSmoke ? ShaderCombo_afx_depth_ps_5_0::AFXSMOKE_1 : ShaderCombo_afx_depth_ps_5_0::AFXSMOKE_0,
                            afxDepthMode,
                            afxD24
                        );

                        ID3D11PixelShader * pPixelShader = nullptr;
                        auto it = m_DepthShaderCombos.find(shaderCombo);
                        if (it != m_DepthShaderCombos.end())
                            pPixelShader = it->second;
                        else {
                            size_t size;
                            void* so = LoadFromAcsShaderFileInMemory(L"afx_depth_ps_5_0.acs", shaderCombo, size);

                            if (so) {
                                Filmmaker::Render::ScopedOwnShaderCreation ownShaderScope;
                                m_pDevice->CreatePixelShader(so, size, NULL, &pPixelShader);
                            }
                            if (so) free(so);

                            m_DepthShaderCombos[shaderCombo] = pPixelShader;
                        }

                        if (pPixelShader) {
                            m_DeviceContext->PSSetShaderResources(0, 1, &m_pNormalDepthTextureSrv);
                            if(compositeSmoke) m_DeviceContext->PSSetShaderResources(1, 1, &m_pSmokeDepthTextureSrv);

                            m_DeviceContext->VSSetShader(m_VertexShader, nullptr, 0);
                            m_DeviceContext->PSSetShader(pPixelShader, nullptr, 0);

                            m_DeviceContext->IASetInputLayout(m_InputLayout);

                            UINT stride = sizeof(Vertex);
                            UINT offset = 0;
                            m_DeviceContext->IASetVertexBuffers(0, 1, &m_VertexBuffer, &stride, &offset);

                            // Draw quad:
                            m_DeviceContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                            m_DeviceContext->Draw(4, 0);

                            m_HasNormalDepth[depthTextureType] = true;
                        }

                        //

                        ID3D11CommandList* pCommandList = nullptr;
                        m_DeviceContext->FinishCommandList(FALSE, &pCommandList);
                        if (pCommandList) {
                            pContext->ExecuteCommandList(pCommandList,
                                TRUE // RestoreContextState has quite some performance impact on TRUE, let's try FALSE first
                            );
                            pCommandList->Release();
                        }
                    }

                    pTexture->Release();
                }

                pResource->Release();
            }
        }
    }

    ID3D11Texture2D * GetDepthTexture(DepthTextureType_e depthTextureType) {
        if (m_HasNormalDepth[depthTextureType]) {
            if (m_pDepthTexture[depthTextureType]) m_pDepthTexture[depthTextureType]->AddRef();
            return m_pDepthTexture[depthTextureType];
        }
        return nullptr;
    }

    // Borrow a readable copy of the engine's original depth-stencil resource.  The R32F
    // compositor target is a normalised radial-depth product and is not a valid DLSS depth input;
    // this copy retains the device-depth encoding while remaining SRV-capable.  The caller owns
    // the returned reference and must release it on the render thread.
    ID3D11Texture2D* GetNormalDepthTexture() {
        if (m_HasNormalDepth[DepthTextureType_R32F] && m_pNormalDepthTexture) {
            m_pNormalDepthTexture->AddRef();
            return m_pNormalDepthTexture;
        }
        return nullptr;
    }


    void OnEndFrame() {
        const bool used = m_HasSmokeDepth || m_HasNormalDepth[0] || m_HasNormalDepth[1];
        m_HasSmokeDepth = false;
        for(int i=0;i<DepthTextureTypeCount;i++) m_HasNormalDepth[i] = false;
        if (used) {
            m_IdleFrames = 0;
        } else if (m_pNormalDepthTexture || m_pSmokeDepthTexture || m_pDepthTexture[0] || m_pDepthTexture[1]) {
            if (++m_IdleFrames >= 120) ReleaseSizeTargets();
        }
    }

private:
    unsigned m_IdleFrames = 0;
    ID3D11Device * m_pDevice = nullptr;
    D3D11_TEXTURE2D_DESC m_DeviceTextureDesc = {};
    ID3D11Texture2D * m_pSmokeDepthTexture = nullptr;
    ID3D11ShaderResourceView* m_pSmokeDepthTextureSrv = nullptr;
    D3D11_TEXTURE2D_DESC m_SmokeDepthTextureDesc = {};
    bool m_HasSmokeDepth = false;
    ID3D11ShaderResourceView* m_pNormalDepthTextureSrv = nullptr;
    ID3D11Texture2D* m_pNormalDepthTexture = nullptr;
    D3D11_TEXTURE2D_DESC m_NormalDepthTextureDesc = {};

    ID3D11Texture2D* m_pDepthTexture[2] = {nullptr,nullptr};
    ID3D11RenderTargetView* m_pDepthTextureRtv[2] = {nullptr,nullptr};
    D3D11_VIEWPORT m_NormalViewPort = {};
    bool m_HasNormalDepth[2] = {false,false};

    ID3D11DeviceContext* m_DeviceContext = nullptr;

    struct CS_CONSTANT_BUFFER {
        float cZNear;
        float cZFar;
        float cOutNear;
        float cOutFar;
        float cNormalFar;
        float unused_c1y;
        float cSkyNear;
        float cSkyFar;
        int cViewportWidth;
        int cViewportHeight;
        int cWidth;
        int cHeight;
        DirectX::XMFLOAT4X4 invViewProj;
    };
    ID3D11Buffer* m_ConstantBuffer = nullptr;

    std::map<int, ID3D11PixelShader*> m_DepthShaderCombos;

    ID3D11VertexShader* m_VertexShader = nullptr;

    ID3D11InputLayout * m_InputLayout = nullptr;

    struct Vertex
    {
        DirectX::XMFLOAT2 xy;
    };
    ID3D11Buffer* m_VertexBuffer = nullptr;

    ID3D11DepthStencilState* m_DepthStencilState = nullptr;

    ID3D11RasterizerState* m_RasterizerState = nullptr;

    ID3D11BlendState* m_BlendState = nullptr;

    bool HasCoreDeps() {
        return m_pDevice && m_DeviceContext && m_ConstantBuffer && m_InputLayout && m_VertexBuffer && m_VertexShader && m_DepthStencilState && m_RasterizerState && m_BlendState;
    }

    void EnsureDepthTexture(DepthTextureType_e depthTextureType) {
        if(nullptr == m_pDevice) return;
        if(nullptr == m_pDepthTexture[depthTextureType]) {
            D3D11_TEXTURE2D_DESC depthTextureDesc;
            depthTextureDesc.Width = m_DeviceTextureDesc.Width;
            depthTextureDesc.Height = m_DeviceTextureDesc.Height;
            depthTextureDesc.MipLevels = 1;
            depthTextureDesc.ArraySize = 1;
            depthTextureDesc.Format = depthTextureType == DepthTextureType_R32F ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
            depthTextureDesc.SampleDesc.Count = 1;
            depthTextureDesc.SampleDesc.Quality = 0;
            depthTextureDesc.Usage = D3D11_USAGE_DEFAULT;
            depthTextureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            depthTextureDesc.CPUAccessFlags = 0;
            depthTextureDesc.MiscFlags = 0;
            m_pDevice->CreateTexture2D(&depthTextureDesc, nullptr, &m_pDepthTexture[depthTextureType]);

            D3D11_RENDER_TARGET_VIEW_DESC rtvbuffer_desc = {};
            rtvbuffer_desc.Format = depthTextureType == DepthTextureType_R32F ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
            rtvbuffer_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            rtvbuffer_desc.Texture2D.MipSlice = 0;
            if (m_pDepthTexture[depthTextureType]) {
                m_pDevice->CreateRenderTargetView(m_pDepthTexture[depthTextureType], &rtvbuffer_desc, &m_pDepthTextureRtv[depthTextureType]);
            }
        }
    }
} g_DepthCompositor;

IDXGISwapChain * g_pSwapChain = nullptr;
UINT g_Present_LastSyncInterval = 0;
UINT g_Present_LastPresentFlags = DXGI_PRESENT_ALLOW_TEARING;
bool g_Present_Suppress = false;
HRESULT g_Present_LastResult = S_OK;
ID3D11Device * g_pDevice = nullptr;
ID3D11DeviceContext * g_pOtherContext = nullptr;
// -1 idle; the BeforeClear callback (main view clear) sets 0, the next clear sets 1, the
// scene target bind sets 2 (upstream advancedfx: captures the right views, not the first bind).
int g_iDraw = -1;

// Set when CAfxRenderCallbackBeforeUi runs -- the documented "world rendered, Panorama UI not yet
// composited" boundary -- and cleared at Present next to g_iDraw. Render-thread state only.
//
// It exists for the pivot marker's late redraw. That redraw re-arms on "a later pass that bound a
// depth buffer", meant to catch the VIEWMODEL pass so the marker lands on top of the gun. But
// Panorama's own passes bind depth too, so the re-arm also fired inside the UI pass and painted
// the marker OVER the Config panel (reported with a screenshot 2026-09-03: the orb sitting on the
// Recovery/Pivot sliders). The scaled-preview guard next to it did not help because that panel was
// open UNscaled. This flag says what the heuristic could not: whether the frame is still in its
// world/viewmodel section at all. After BeforeUi, it is not, and nothing may be redrawn.
bool g_BeforeUiFiredThisPresent = false;
// Set once the Environment composite ran this present, cleared at Present. Render-thread state only.
bool g_EnvironmentCompositedThisPresent = false;
bool g_NativeScopeDrawnThisPresent = false;
thread_local bool g_bInOwnDraw = false;
static void ResetScopeCompositeTarget();
static void ResetSmokeAbsorbance();
static void ResetShaderPointerCaches();
bool g_bDetectSmoke = false;
bool g_bDetectSmoke2 = false;
bool g_bDetectedSmoke = false;
ID3D11DepthStencilView* g_pSmokeDepthStencilView = nullptr;

extern void ErrorBox(char const * messageText);

/*
enum class ViewPass_e {
    None = 0,
    BeforeGameOverlay = 1
};

struct ViewPasses_s {
public:
    std::queue<ViewPass_e> Queue;
};

class CAfxShaderResourceViews {
public:
    static ID3D11ShaderResourceView* GetView(ID3D11Resource* pResource) {
        std::shared_lock<std::shared_timed_mutex> lock(m_SharedMutex);
        auto result = m_Resource2View.find(pResource);
        if (result != m_Resource2View.end())
            return result->second;
        return nullptr;
    }

    static ID3D11Resource* GetResource(ID3D11ShaderResourceView* pView) {
        std::shared_lock<std::shared_timed_mutex> lock(m_SharedMutex);
        auto result = m_View2Resource.find(pView);
        if (result != m_View2Resource.end())
            return result->second;
        return nullptr;
    }


    static void Hook(ID3D11Resource* pResource, ID3D11ShaderResourceView* pShaderResourceView) {
        {
            std::shared_lock<std::shared_timed_mutex> lock(m_SharedMutex);
            if (m_View2Resource.find(pShaderResourceView) != m_View2Resource.end()) return;
        }
        std::unique_lock<std::shared_timed_mutex> lock(m_SharedMutex);
        if (!m_View2Resource.emplace(pShaderResourceView, pResource).second) return;
        m_Resource2View.emplace(pResource, pShaderResourceView);
        HookVtable(pShaderResourceView);
    }

    static void Clear() {
        std::unique_lock<std::shared_timed_mutex> lock(m_SharedMutex);
        m_Resource2View.clear();
        m_View2Resource.clear();
    }

private:
    static std::shared_timed_mutex m_SharedMutex;
    static std::map<ID3D11Resource*, ID3D11ShaderResourceView*> m_Resource2View;
    static std::map<ID3D11ShaderResourceView*, ID3D11Resource*> m_View2Resource;

    typedef ULONG(STDMETHODCALLTYPE* Release_t)(IUnknown* pThis);

    static std::shared_timed_mutex m_VtableSharedMutex;
    static std::map<Release_t, Release_t> m_VtableHooks;

    static void OnDelete(IUnknown* pThis) {
        {
            std::shared_lock<std::shared_timed_mutex> lock(m_SharedMutex);
            if (m_View2Resource.find(static_cast<ID3D11ShaderResourceView*>(pThis)) == m_View2Resource.end()) return;
        }
        std::unique_lock<std::shared_timed_mutex> lock(m_SharedMutex);
        auto result = m_View2Resource.find(static_cast<ID3D11ShaderResourceView*>(pThis));
        if (result == m_View2Resource.end()) return;
        m_Resource2View.erase(result->second);
        m_View2Resource.erase(result);
    }

    static ULONG STDMETHODCALLTYPE NewRelease(IUnknown* pThis) {
        void** vtable = *(void***)pThis;
        Release_t pRelease = (Release_t)vtable[2];
        ULONG result;
        {
            std::shared_lock<std::shared_timed_mutex> lock(m_VtableSharedMutex);
            result = m_VtableHooks.find(pRelease)->second(pThis);
        }
        if (0 == result) {
            OnDelete(pThis);
        }
        return result;
    }

    static void HookVtable(IUnknown* pUnknown) {
        void** vtable = *(void***)pUnknown;
        Release_t pRelease = (Release_t)vtable[2];
        {
            std::shared_lock<std::shared_timed_mutex> lock(m_VtableSharedMutex);
            if (m_VtableHooks.find(pRelease) != m_VtableHooks.end()) return;
        }
        std::unique_lock<std::shared_timed_mutex> lock(m_VtableSharedMutex);
        if (m_VtableHooks.find(pRelease) != m_VtableHooks.end()) return;

        Release_t oldRelease = pRelease;
        DetourTransactionBegin();
        DetourUpdateThread(GetCurrentThread());
        DetourAttach(&(PVOID&)pRelease, NewRelease);
        if (NO_ERROR != DetourTransactionCommit()) {
            ErrorBox("CAfxShaderResourceViews::HookVtable Failed hooking on IUnknown.");
        } else m_VtableHooks.emplace(oldRelease, pRelease);
    }
};

std::shared_timed_mutex CAfxShaderResourceViews::m_SharedMutex;
std::map<ID3D11Resource*, ID3D11ShaderResourceView*> CAfxShaderResourceViews::m_Resource2View;
std::map<ID3D11ShaderResourceView*, ID3D11Resource*> CAfxShaderResourceViews::m_View2Resource;
std::shared_timed_mutex CAfxShaderResourceViews::m_VtableSharedMutex;
std::map<CAfxShaderResourceViews::Release_t, CAfxShaderResourceViews::Release_t> CAfxShaderResourceViews::m_VtableHooks;

typedef HRESULT (STDMETHODCALLTYPE * CreateShaderResourceView_t)(ID3D11Device* This,
    _In_  ID3D11Resource* pResource,
    _In_opt_  const D3D11_SHADER_RESOURCE_VIEW_DESC* pDesc,
    _COM_Outptr_opt_  ID3D11ShaderResourceView** ppSRView);

CreateShaderResourceView_t g_Old_CreateShaderResourceView = nullptr;

HRESULT STDMETHODCALLTYPE New_CreateShaderResourceView(ID3D11Device* This,
    _In_  ID3D11Resource* pResource,
    _In_opt_  const D3D11_SHADER_RESOURCE_VIEW_DESC* pDesc,
    _COM_Outptr_opt_  ID3D11ShaderResourceView** ppSRView) {
    HRESULT result = g_Old_CreateShaderResourceView(This, pResource, pDesc, ppSRView);

    if (SUCCEEDED(result) && pResource && pDesc && ppSRView && *ppSRView) {
        CAfxShaderResourceViews::Hook(pResource, *ppSRView);
    }

    return result;
}*/

typedef HRESULT (STDMETHODCALLTYPE * CreateRenderTargetView_t)( ID3D11Device * This,
            /* [annotation] */ 
            _In_  ID3D11Resource *pResource,
            /* [annotation] */ 
            _In_opt_  const D3D11_RENDER_TARGET_VIEW_DESC *pDesc,
            /* [annotation] */ 
            _COM_Outptr_opt_  ID3D11RenderTargetView **ppRTView);

typedef HRESULT (STDMETHODCALLTYPE * CreateVertexShader_t)(ID3D11Device* This,
            _In_ const void* pBytecode, SIZE_T BytecodeLength,
            _In_opt_ ID3D11ClassLinkage* pClassLinkage,
            _COM_Outptr_ ID3D11VertexShader** ppVertexShader);

typedef HRESULT (STDMETHODCALLTYPE * CreatePixelShader_t)(ID3D11Device* This,
            _In_ const void* pBytecode, SIZE_T BytecodeLength,
            _In_opt_ ID3D11ClassLinkage* pClassLinkage,
            _COM_Outptr_ ID3D11PixelShader** ppPixelShader);

CreateRenderTargetView_t g_Old_CreateRenderTargetView = nullptr;
CreateVertexShader_t g_Old_CreateVertexShader = nullptr;
CreatePixelShader_t g_Old_CreatePixelShader = nullptr;

// The outermost shader creation on this thread. Our detours create derived shaders through the same
// hooked device; those count as the outer call's hook work, not as CS2 shaders (RenderShaderCost).
thread_local int g_shaderCreateDepth = 0;
void RenderShaderCost_OwnWork(bool begin) { g_shaderCreateDepth += begin ? 1 : -1; }
struct ShaderCreateTiming {
    const bool outer = g_shaderCreateDepth++ == 0;
    const long long start = outer ? QpcNow() : 0;
    long long engineEnd = 0;
    void EngineDone() { if (outer) engineEnd = QpcNow(); }
    ~ShaderCreateTiming() {
        --g_shaderCreateDepth;
        if (outer && engineEnd) NoteShaderCreated(engineEnd - start, QpcNow() - engineEnd);
    }
};

HRESULT STDMETHODCALLTYPE New_CreateVertexShader(ID3D11Device* This, const void* pBytecode,
    SIZE_T BytecodeLength, ID3D11ClassLinkage* pClassLinkage,
    ID3D11VertexShader** ppVertexShader) {
    if (Filmmaker::Render::IsOwnShaderCreationActive())
        return g_Old_CreateVertexShader(This, pBytecode, BytecodeLength, pClassLinkage, ppVertexShader);
    ShaderCreateTiming timing;
    const HRESULT result = g_Old_CreateVertexShader(This, pBytecode, BytecodeLength,
        pClassLinkage, ppVertexShader);
    timing.EngineDone();
    // Do not re-enable the old unsynchronized diagnostic bytecode map on compile workers.
    // The foliage observer only reflects verified bindings into shader-owned private data.
    if (SUCCEEDED(result) && ppVertexShader && *ppVertexShader){
        try {
            if (!Filmmaker::SmokeAppearance::CreatingShader()) Filmmaker::SmokeAppearance::NoteVertexShader(*ppVertexShader, pBytecode, BytecodeLength);
            if (!Filmmaker::WorldWarp::CreatingShader()) Filmmaker::WorldWarp::NoteVertexShader(*ppVertexShader, pBytecode, BytecodeLength);
            Filmmaker::Environment::NoteFoliageShader(*ppVertexShader, pBytecode, BytecodeLength);
            Filmmaker::Environment::NoteViewmodelShader(*ppVertexShader, pBytecode, BytecodeLength);
            Filmmaker::Environment::NoteAnimatedCasterShader(*ppVertexShader, pBytecode, BytecodeLength);
            Filmmaker::RtLighting::RtLightingPipeline::Instance().NoteVertexShaderCreated(*ppVertexShader, nullptr);
        } catch (...) {}
    }
    return result;
}

HRESULT STDMETHODCALLTYPE New_CreatePixelShader(ID3D11Device* This, const void* pBytecode,
    SIZE_T BytecodeLength, ID3D11ClassLinkage* pClassLinkage,
    ID3D11PixelShader** ppPixelShader) {
    if (Filmmaker::Render::IsOwnShaderCreationActive())
        return g_Old_CreatePixelShader(This, pBytecode, BytecodeLength, pClassLinkage, ppPixelShader);
    ShaderCreateTiming timing;
    const HRESULT result = g_Old_CreatePixelShader(This, pBytecode, BytecodeLength,
        pClassLinkage, ppPixelShader);
    timing.EngineDone();
    if (SUCCEEDED(result) && ppPixelShader && *ppPixelShader && !Filmmaker::SmokeAppearance::CreatingShader()) {
        try {
            Filmmaker::Environment::NoteAnimatedCasterPixelShader(*ppPixelShader, pBytecode, BytecodeLength);
            Filmmaker::Environment::NoteNativeMaterialPixelShader(*ppPixelShader, pBytecode, BytecodeLength);
            Filmmaker::SmokeAppearance::NotePixelShader(*ppPixelShader, pBytecode, BytecodeLength);
            Filmmaker::RtLighting::RtLightingPipeline::Instance().NotePixelShaderCreated(*ppPixelShader, pBytecode, BytecodeLength);
        } catch (...) {}
    }
    return result;
}

typedef HRESULT (STDMETHODCALLTYPE* CreateComputeShader_t)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11ComputeShader**);
CreateComputeShader_t g_Old_CreateComputeShader = nullptr;
HRESULT STDMETHODCALLTYPE New_CreateComputeShader(ID3D11Device* This, const void* code, SIZE_T bytes,
    ID3D11ClassLinkage* linkage, ID3D11ComputeShader** shader) {
    if (Filmmaker::Render::IsOwnShaderCreationActive())
        return g_Old_CreateComputeShader(This, code, bytes, linkage, shader);
    const HRESULT result = g_Old_CreateComputeShader(This, code, bytes, linkage, shader);
    if (SUCCEEDED(result) && shader && *shader) {
        try {
            Filmmaker::Relight::NoteNativeClusterShader(*shader, code, bytes);
            if (!Filmmaker::SmokeAppearance::CreatingShader())
                Filmmaker::SmokeAppearance::NoteComputeShader(*shader, code, bytes);
        } catch (...) {}
    }
    return result;
}

static void AfxRtResetBridgeState(bool deviceChanged, UINT newW, UINT newH);

HRESULT STDMETHODCALLTYPE New_CreateRenderTargetView(  ID3D11Device * This,
            /* [annotation] */ 
            _In_  ID3D11Resource *pResource,
            /* [annotation] */ 
            _In_opt_  const D3D11_RENDER_TARGET_VIEW_DESC *pDesc,
            /* [annotation] */ 
            _COM_Outptr_opt_  ID3D11RenderTargetView **ppRTView) {
    
    HRESULT result = g_Old_CreateRenderTargetView(This, pResource, pDesc, ppRTView);

    if (SUCCEEDED(result) && ppRTView && *ppRTView
    &&g_pSwapChain // can be nullptr e.g. when people forget to "disable service" on FACEIT anti cheat.
    ) {
        ID3D11Texture2D * pTexture = nullptr;
        HRESULT result2 = g_pSwapChain->GetBuffer(0,__uuidof(ID3D11Texture2D), (void**)&pTexture);
        if(SUCCEEDED(result2)) {
            // Rebuild only for a NEW target. Overlays and injected runtimes (ReShade, RTSS, ...)
            // can create views on the same back buffer every frame; tearing down and recreating
            // every device resource for each of those churned shaders/buffers 20-30x a second
            // (user crash report 2026-10-13) and raced the render thread's users of them.
            static struct { void* device; void* swapChain; void* texture; UINT width, height, samples; DXGI_FORMAT format; } s_Target = {};
            D3D11_TEXTURE2D_DESC targetDesc = {};
            if (pResource == pTexture) pTexture->GetDesc(&targetDesc);
            const bool sameTarget = pResource == pTexture && g_pDevice == This
                && s_Target.device == This && s_Target.swapChain == g_pSwapChain && s_Target.texture == pTexture
                && s_Target.width == targetDesc.Width && s_Target.height == targetDesc.Height
                && s_Target.samples == targetDesc.SampleDesc.Count && s_Target.format == targetDesc.Format;
            static unsigned long long s_SkippedViews = 0;
            if (sameTarget) ++s_SkippedViews;
            if(pResource == pTexture && !sameTarget) {
                s_Target = { This, g_pSwapChain, pTexture, targetDesc.Width, targetDesc.Height, targetDesc.SampleDesc.Count, targetDesc.Format };
                g_TargetRebuildGeneration.fetch_add(1, std::memory_order_release);
                g_LiveWorldRefStoredToken.store(0, std::memory_order_release);
                const bool deviceChanged = (g_pDevice != This);
                Filmmaker::MvmDebugLog_LinefAlways("dx11.target", "%s device=%p swapchain=%p backbuffer=%p %ux%u fmt=%d samples=%u (skipped %llu same-target views)",
                    deviceChanged ? "rebuild" : "resize",
                    (void*)This, (void*)g_pSwapChain, (void*)pTexture, targetDesc.Width, targetDesc.Height, (int)targetDesc.Format,
                    targetDesc.SampleDesc.Count, s_SkippedViews);
                s_SkippedViews = 0;

                if (deviceChanged) {
                    if (g_pDevice) {
                        if (g_HasRetiringCaptures.load(std::memory_order_acquire)) {
                            ID3D11DeviceContext* oldCtx = nullptr;
                            g_pDevice->GetImmediateContext(&oldCtx);
                            ReapRetiringCaptures(oldCtx, true);
                            if (oldCtx) oldCtx->Release();
                        }
                        g_NoDraw.OnTargetEnd();
                        g_DepthCompositor.OnTargetEnd();
                        g_CampathDrawer.EndDevice();
                        g_ViewportScaler.EndDevice();
                        AfxViewportScaler::EndDevice();
                        g_FisheyePass.EndDevice();
                        g_ReShadeScenePass.EndDevice();
                        Filmmaker::PostPassShared::EndDevice();
                        Filmmaker::LensFx_EndDevice();
                        Filmmaker::LensRain_EndDevice();
                        Filmmaker::LensSunLocator_EndDevice();
                        Filmmaker::WorldWarp::EndDevice();
                        Filmmaker::WorldDecals::EndDevice();
                        Filmmaker::EffectNodes::EndDevice();
                        AfxContactShadow::EndDevice();
                        AfxRenderPass::EndDevice();
                        Filmmaker::AutoExposure_EndDevice();
                        Filmmaker::SmokeAppearance::EndDevice();
                        Filmmaker::SkyGpuRotation_EndDevice();
                        Filmmaker::Relight::EndLightmap();
                        Filmmaker::Relight::EndNativeCluster();
                        Filmmaker::Environment::EndDevice();
                        Filmmaker::RtLighting::RtLightingPipeline::Instance().Shutdown();
                        AfxRtResetBridgeState(true, 0u, 0u);
                        Filmmaker::CustomShadowAtlas_EndDevice();
                        Filmmaker::NativeUi_EndDevice();
                        ResetScopeCompositeTarget();
                        ResetSmokeAbsorbance();
                        ResetShaderPointerCaches();
                        ID3D11Device* oldDevice = nullptr;
                        {
                            std::lock_guard<std::mutex> lk(g_DeviceMutex);
                            oldDevice = g_pDevice;
                            g_pDevice = nullptr;
                        }
                        if (oldDevice) oldDevice->Release();
                    }

                    g_DepthCompositor.OnTargetBegin(This, pTexture);
                    g_NoDraw.OnTargetBegin(This);
                    {
                        std::lock_guard<std::mutex> lk(g_DeviceMutex);
                        g_pDevice = This;
                        g_pDevice->AddRef();
                    }
                    // Render-resolution RE: arm the CreateTexture2D stack probe on the live device.
                    // Inert unless "render rtprobe on" was issued (see Filmmaker/Render/RenderTargetProbe.h).
                    Filmmaker::RenderTargetProbe_AttachDevice(This);
                    Filmmaker::PostPassShared::BeginDevice(This);
                    g_CampathDrawer.BeginDevice(This);
                    g_ViewportScaler.BeginDevice(This);
                    g_FisheyePass.BeginDevice(This);
                    g_ReShadeScenePass.BeginDevice(This);
                    Filmmaker::LensFx_BeginDevice(This);
                    Filmmaker::LensRain_BeginDevice(This);
                    Filmmaker::WorldWarp::BeginDevice(This);
                    Filmmaker::WorldDecals::BeginDevice(This);
                    Filmmaker::EffectNodes::BeginDevice(This);
                    AfxContactShadow::BeginDevice(This);
                    AfxRenderPass::BeginDevice(This);
                    Filmmaker::Environment::BeginDevice(This, true);
                    Filmmaker::CustomShadowAtlas_BeginDevice(This);
                } else {
                    // Window resize / backbuffer swap on the SAME ID3D11Device: refresh only
                    // swapchain-sized targets and preserve all device-scoped shaders and contexts.
                    g_DepthCompositor.OnResize(pTexture);
                    g_ViewportScaler.ReleaseTemp();
                    AfxViewportScaler::OnResize();
                    g_FisheyePass.ReleaseTemp();
                    g_ReShadeScenePass.ReleaseCopy();
                    Filmmaker::PostPassShared::OnResize();
                    AfxRenderPass::ReleaseTransientSurfaces();
                    Filmmaker::EffectNodes::EndDevice();
                    Filmmaker::EffectNodes::BeginDevice(This);
                    AfxContactShadow::EndDevice();
                    AfxContactShadow::BeginDevice(This);
                    ResetScopeCompositeTarget();
                    ResetSmokeAbsorbance();
                    AfxRtResetBridgeState(false, targetDesc.Width, targetDesc.Height);
                }
            }
            pTexture->Release();
        }
    }

    return result;
}


typedef void (STDMETHODCALLTYPE * ClearDepthStencilView_t)( ID3D11DeviceContext * This, 
    /* [annotation] */ 
    _In_  ID3D11DepthStencilView *pDepthStencilView,
    /* [annotation] */ 
    _In_  UINT ClearFlags,
    /* [annotation] */ 
    _In_  FLOAT Depth,
    /* [annotation] */ 
    _In_  UINT8 Stencil);

ClearDepthStencilView_t g_Old_ClearDepthStencilView = nullptr;

ID3D11RenderTargetView * g_pCurrentRenderTargetView = nullptr;
ID3D11DepthStencilView * g_pCurrentDepthStencilView = nullptr;
// Where the pivot marker's late redraw lands. Kept apart from the scene views above: those are
// the WORLD depth that Environment, Lens and the render passes read, and pointing them at the
// viewmodel pass (which holds only the gun) put the clouds in front of the whole map.
ID3D11RenderTargetView * g_pRedrawRenderTargetView = nullptr;
ID3D11DepthStencilView * g_pRedrawDepthStencilView = nullptr;

namespace {

// ID3D11View::GetResource returns an owned reference.  These two accessors intentionally convert
// it back to a same-frame borrowed pointer: the DLSS driver takes its own reference immediately
// after the lookup, while the engine still owns the bound view for this callback.
template <typename ViewT>
ID3D11Resource* BorrowBoundResource(ViewT* view) {
    if (!view) return nullptr;
    ID3D11Resource* resource = nullptr;
    view->GetResource(&resource);
    if (resource) resource->Release();
    return resource;
}

} // namespace

ID3D11RenderTargetView* RenderSystemDX11_GetSceneColorRtv() {
    return g_pCurrentRenderTargetView;
}

ID3D11Resource* RenderSystemDX11_GetSceneColorResource() {
    return BorrowBoundResource(g_pCurrentRenderTargetView);
}

ID3D11Resource* RenderSystemDX11_GetSceneDepthResource() {
    return BorrowBoundResource(g_pCurrentDepthStencilView);
}

ID3D11Resource* RenderSystemDX11_GetReadableSceneDepthResource() {
    return g_DepthCompositor.GetNormalDepthTexture();
}

namespace {

// Bounded, opt-in raster-state trace for the render-resolution investigation. A physically
// enlarged target with only a real-size image in its top-left can be caused either by stale
// viewport/scissor state or by a later compute/post pass that never uses the rasterizer. Log
// unique states only while mvm_debug and the experimental scaling path are active so normal
// users pay only the two cheap guards below.
std::mutex g_renderRasterProbeMutex;
std::set<std::string> g_renderRasterProbeSeen;

std::string AfxDescribeCodeAddress(void* address) {
    HMODULE module = nullptr;
    if(!address || !::GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)address, &module) || !module) {
        char text[32] = {};
        snprintf(text, sizeof(text), "%p", address);
        return text;
    }

    char path[MAX_PATH] = {};
    ::GetModuleFileNameA(module, path, MAX_PATH);
    const char* name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    char text[MAX_PATH + 48] = {};
    snprintf(text, sizeof(text), "%s+0x%llx", name,
        (unsigned long long)((uintptr_t)address - (uintptr_t)module));
    return text;
}

bool AfxGetRenderTargetDesc(
    ID3D11RenderTargetView* view, D3D11_TEXTURE2D_DESC& desc) {
    if(!view) return false;
    ID3D11Resource* resource = nullptr;
    view->GetResource(&resource);
    if(!resource) return false;
    ID3D11Texture2D* texture = nullptr;
    const HRESULT hr = resource->QueryInterface(
        __uuidof(ID3D11Texture2D), (void**)&texture);
    resource->Release();
    if(FAILED(hr) || !texture) return false;
    texture->GetDesc(&desc);
    texture->Release();
    return true;
}

bool AfxGetBoundRenderTargetDesc(
    ID3D11DeviceContext* context, D3D11_TEXTURE2D_DESC& desc) {
    ID3D11RenderTargetView* view = nullptr;
    context->OMGetRenderTargets(1, &view, nullptr);
    if(!view) return false;
    const bool result = AfxGetRenderTargetDesc(view, desc);
    view->Release();
    return result;
}

bool AfxIsScaledSceneTarget(const D3D11_TEXTURE2D_DESC& desc) {
    unsigned sourceWidth = 0, sourceHeight = 0, targetWidth = 0, targetHeight = 0;
    return Filmmaker::RenderEngineSize_TargetDimensions(
        sourceWidth, sourceHeight, targetWidth, targetHeight)
        && desc.Width == targetWidth && desc.Height == targetHeight;
}

bool AfxRememberRasterProbe(const std::string& signature) {
    std::lock_guard<std::mutex> lock(g_renderRasterProbeMutex);
    if(g_renderRasterProbeSeen.size() >= 256) return false;
    return g_renderRasterProbeSeen.insert(signature).second;
}

void AfxProbeScaledTargetBind(
    ID3D11DeviceContext* context, ID3D11RenderTargetView* view, void* caller) {
    if(!Filmmaker::MvmDebugLog_Active()
        || !Filmmaker::RenderSupersample_ViewportAdjustmentActive()) return;

    D3D11_TEXTURE2D_DESC target = {};
    if(!AfxGetRenderTargetDesc(view, target) || !AfxIsScaledSceneTarget(target)) return;

    D3D11_VIEWPORT vp = {};
    UINT numViewports = 1;
    context->RSGetViewports(&numViewports, &vp);
    D3D11_RECT scissor = {};
    UINT numScissors = 1;
    context->RSGetScissorRects(&numScissors, &scissor);

    char signature[384] = {};
    snprintf(signature, sizeof(signature),
        "bind|%p|%ux%u|%d|%u|%u|%.2f,%.2f,%.2f,%.2f|%u|%ld,%ld,%ld,%ld",
        caller, target.Width, target.Height, (int)target.Format,
        target.SampleDesc.Count, numViewports,
        vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height, numScissors,
        scissor.left, scissor.top, scissor.right, scissor.bottom);
    if(!AfxRememberRasterProbe(signature)) return;

    Filmmaker::MvmDebugLog_LinefAlways("render.raster.bind",
        "caller=%s target=%ux%u fmt=%d samples=%u vpCount=%u vp=%.2f,%.2f %.2fx%.2f "
        "scCount=%u sc=%ld,%ld..%ld,%ld",
        AfxDescribeCodeAddress(caller).c_str(), target.Width, target.Height,
        (int)target.Format, target.SampleDesc.Count, numViewports,
        vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height, numScissors,
        scissor.left, scissor.top, scissor.right, scissor.bottom);
}

void AfxProbeViewportSet(
    ID3D11DeviceContext* context, void* caller, UINT count,
    const D3D11_VIEWPORT* requested, const D3D11_VIEWPORT* effective) {
    if(!Filmmaker::MvmDebugLog_Active() || !requested || !effective
        || !Filmmaker::RenderSupersample_ViewportAdjustmentActive()) return;
    D3D11_TEXTURE2D_DESC target = {};
    if(!AfxGetBoundRenderTargetDesc(context, target) || !AfxIsScaledSceneTarget(target)) return;

    char signature[384] = {};
    snprintf(signature, sizeof(signature),
        "vp|%p|%u|%.2f,%.2f,%.2f,%.2f|%.2f,%.2f,%.2f,%.2f",
        caller, count, requested[0].TopLeftX, requested[0].TopLeftY,
        requested[0].Width, requested[0].Height, effective[0].TopLeftX,
        effective[0].TopLeftY, effective[0].Width, effective[0].Height);
    if(!AfxRememberRasterProbe(signature)) return;

    Filmmaker::MvmDebugLog_LinefAlways("render.raster.viewport",
        "caller=%s target=%ux%u count=%u requested=%.2f,%.2f %.2fx%.2f "
        "effective=%.2f,%.2f %.2fx%.2f adjusted=%d",
        AfxDescribeCodeAddress(caller).c_str(), target.Width, target.Height, count,
        requested[0].TopLeftX, requested[0].TopLeftY, requested[0].Width,
        requested[0].Height, effective[0].TopLeftX, effective[0].TopLeftY,
        effective[0].Width, effective[0].Height,
        0 != memcmp(&requested[0], &effective[0], sizeof(D3D11_VIEWPORT)) ? 1 : 0);
}

void AfxProbeScissorSet(
    ID3D11DeviceContext* context, void* caller, UINT count,
    const D3D11_RECT* requested, const D3D11_RECT* effective) {
    if(!Filmmaker::MvmDebugLog_Active() || !requested || !effective
        || !Filmmaker::RenderSupersample_ViewportAdjustmentActive()) return;
    D3D11_TEXTURE2D_DESC target = {};
    if(!AfxGetBoundRenderTargetDesc(context, target) || !AfxIsScaledSceneTarget(target)) return;

    char signature[320] = {};
    snprintf(signature, sizeof(signature),
        "sc|%p|%u|%ld,%ld,%ld,%ld|%ld,%ld,%ld,%ld", caller, count,
        requested[0].left, requested[0].top, requested[0].right, requested[0].bottom,
        effective[0].left, effective[0].top, effective[0].right, effective[0].bottom);
    if(!AfxRememberRasterProbe(signature)) return;

    Filmmaker::MvmDebugLog_LinefAlways("render.raster.scissor",
        "caller=%s target=%ux%u count=%u requested=%ld,%ld..%ld,%ld "
        "effective=%ld,%ld..%ld,%ld adjusted=%d",
        AfxDescribeCodeAddress(caller).c_str(), target.Width, target.Height, count,
        requested[0].left, requested[0].top, requested[0].right, requested[0].bottom,
        effective[0].left, effective[0].top, effective[0].right, effective[0].bottom,
        0 != memcmp(&requested[0], &effective[0], sizeof(D3D11_RECT)) ? 1 : 0);
}

// Owner hunt for the source-sized full-scene scissor that confines the world pass to the
// original-resolution corner of the enlarged target. The immediate D3D caller is only the
// rendersystemdx11 wrapper (+0x5f3c4); the full stack is what identifies the upstream
// client/SceneSystem code that constructed the logical view rectangle. Unique stacks only,
// hard-capped, and only while mvm_debug plus the experimental engine-size path are active.
void AfxProbeScissorOwnerStack(UINT count, const D3D11_RECT* rects) {
    if(!Filmmaker::MvmDebugLog_Active() || !rects || !count) return;
    unsigned sourceW = 0, sourceH = 0, targetW = 0, targetH = 0;
    if(!Filmmaker::RenderEngineSize_TargetDimensions(sourceW, sourceH, targetW, targetH)) return;
    const D3D11_RECT& r = rects[0];
    // Source-sized full-scene rectangle, including the measured one-pixel-short variant.
    if(r.left != 0 || r.top != 0) return;
    if(r.right < (LONG)sourceW - 1 || r.right > (LONG)sourceW
        || r.bottom < (LONG)sourceH - 1 || r.bottom > (LONG)sourceH) return;

    typedef USHORT (NTAPI *CaptureStack_t)(ULONG, ULONG, PVOID*, PULONG);
    static CaptureStack_t s_capture = (CaptureStack_t)::GetProcAddress(
        ::GetModuleHandleA("ntdll.dll"), "RtlCaptureStackBackTrace");
    if(!s_capture) return;

    void* frames[24] = {};
    // Skip this probe and the New_RSSetScissorRects detour frame itself.
    const USHORT captured = s_capture(2, 24, frames, nullptr);
    if(captured < 2) return;

    char signature[128] = {};
    snprintf(signature, sizeof(signature), "scstack|%p|%p|%p|%p|%ld,%ld",
        frames[0], captured > 1 ? frames[1] : nullptr, captured > 2 ? frames[2] : nullptr,
        captured > 3 ? frames[3] : nullptr, r.right, r.bottom);
    if(!AfxRememberRasterProbe(signature)) return;

    static std::atomic<unsigned> s_stacksLogged{ 0 };
    const unsigned stackIndex = s_stacksLogged.fetch_add(1, std::memory_order_relaxed);
    if(stackIndex >= 12) return;

    Filmmaker::MvmDebugLog_LinefAlways("render.raster.scstack",
        "stack=%u rect=%ld,%ld..%ld,%ld frames=%u", stackIndex,
        r.left, r.top, r.right, r.bottom, (unsigned)captured);
    for(USHORT i = 0; i < captured; ++i) {
        Filmmaker::MvmDebugLog_LinefAlways("render.raster.scstack",
            "stack=%u frame=%u %s", stackIndex, (unsigned)i,
            AfxDescribeCodeAddress(frames[i]).c_str());
    }
}

std::atomic<unsigned> g_renderGpuWorkProbeCount{ 0 };

const char* AfxDimensionConstantLabel(UINT raw, float value) {
    if(raw == 1600u) return "uint-width-source";
    if(raw == 1200u) return "uint-height-source";
    if(raw == 2880u) return "uint-width-target";
    if(raw == 2160u) return "uint-height-target";
    struct Candidate { float value; const char* label; };
    static const Candidate candidates[] = {
        {1600.0f, "float-width-source"}, {1200.0f, "float-height-source"},
        {2880.0f, "float-width-target"}, {2160.0f, "float-height-target"},
        {1.8f, "target-over-source"}, {1.0f / 1.8f, "source-over-target"},
        {2.0f / 1.8f, "two-source-over-target"},
        {1.0f / 1600.0f, "inv-width-source"}, {1.0f / 1200.0f, "inv-height-source"},
        {1.0f / 2880.0f, "inv-width-target"}, {1.0f / 2160.0f, "inv-height-target"},
        {2.0f / 1600.0f, "two-over-width-source"},
        {2.0f / 1200.0f, "two-over-height-source"},
        {2.0f / 2880.0f, "two-over-width-target"},
        {2.0f / 2160.0f, "two-over-height-target"}
    };
    for(const Candidate& candidate : candidates) {
        const float tolerance = std::fabs(candidate.value) * 0.0001f + 0.00000001f;
        if(std::fabs(value - candidate.value) <= tolerance) return candidate.label;
    }
    return nullptr;
}

void AfxProbeConstantBuffer(
    ID3D11DeviceContext* context, ID3D11Buffer* buffer,
    const char* stage, UINT slot) {
    if(!buffer) return;
    D3D11_BUFFER_DESC sourceDesc = {};
    buffer->GetDesc(&sourceDesc);
    Filmmaker::MvmDebugLog_LinefAlways("render.raster.constant",
        "stage=%s slot=%u bytes=%u usage=%d cpu=0x%x",
        stage, slot, sourceDesc.ByteWidth, (int)sourceDesc.Usage, sourceDesc.CPUAccessFlags);

    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    if(!device) return;
    D3D11_BUFFER_DESC stagingDesc = sourceDesc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;
    stagingDesc.StructureByteStride = 0;
    ID3D11Buffer* staging = nullptr;
    const HRESULT createResult = device->CreateBuffer(&stagingDesc, nullptr, &staging);
    device->Release();
    if(FAILED(createResult) || !staging) {
        Filmmaker::MvmDebugLog_LinefAlways("render.raster.constant",
            "stage=%s slot=%u staging-create-failed hr=0x%08x", stage, slot, createResult);
        return;
    }

    context->CopyResource(staging, buffer);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    const HRESULT mapResult = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
    if(SUCCEEDED(mapResult) && mapped.pData) {
        const unsigned char* bytes = (const unsigned char*)mapped.pData;
        unsigned matches = 0;
        for(UINT offset = 0; offset + sizeof(UINT) <= sourceDesc.ByteWidth; offset += sizeof(UINT)) {
            UINT raw = 0;
            float value = 0.0f;
            memcpy(&raw, bytes + offset, sizeof(raw));
            memcpy(&value, bytes + offset, sizeof(value));
            const char* label = AfxDimensionConstantLabel(raw, value);
            if(label && matches++ < 32) {
                Filmmaker::MvmDebugLog_LinefAlways("render.raster.constant",
                    "stage=%s slot=%u offset=0x%x raw=0x%08x float=%.9g match=%s",
                    stage, slot, offset, raw, value, label);
            }
        }
        context->Unmap(staging, 0);
    } else {
        Filmmaker::MvmDebugLog_LinefAlways("render.raster.constant",
            "stage=%s slot=%u staging-map-failed hr=0x%08x", stage, slot, mapResult);
    }
    staging->Release();
}

void AfxProbeCompositeInputs(ID3D11DeviceContext* context) {
    ID3D11Buffer* buffers[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT] = {};
    context->VSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, buffers);
    for(UINT slot = 0; slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; ++slot) {
        if(buffers[slot]) {
            AfxProbeConstantBuffer(context, buffers[slot], "VS", slot);
            buffers[slot]->Release();
            buffers[slot] = nullptr;
        }
    }
    context->PSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, buffers);
    for(UINT slot = 0; slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; ++slot) {
        if(buffers[slot]) {
            AfxProbeConstantBuffer(context, buffers[slot], "PS", slot);
            buffers[slot]->Release();
            buffers[slot] = nullptr;
        }
    }

    ID3D11ShaderResourceView* views[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT] = {};
    context->PSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, views);
    for(UINT slot = 0; slot < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; ++slot) {
        ID3D11ShaderResourceView* view = views[slot];
        if(!view) continue;
        ID3D11Resource* resource = nullptr;
        view->GetResource(&resource);
        ID3D11Texture2D* texture = nullptr;
        if(resource && SUCCEEDED(resource->QueryInterface(
            __uuidof(ID3D11Texture2D), (void**)&texture)) && texture) {
            D3D11_TEXTURE2D_DESC desc = {};
            texture->GetDesc(&desc);
            Filmmaker::MvmDebugLog_LinefAlways("render.raster.input",
                "stage=PS slot=%u texture=%ux%u fmt=%d samples=%u mips=%u bind=0x%x",
                slot, desc.Width, desc.Height, (int)desc.Format,
                desc.SampleDesc.Count, desc.MipLevels, desc.BindFlags);
            texture->Release();
        }
        if(resource) resource->Release();
        view->Release();
    }
}

bool AfxGetTextureDesc(ID3D11Resource* resource, D3D11_TEXTURE2D_DESC& desc) {
    if(!resource) return false;
    ID3D11Texture2D* texture = nullptr;
    if(FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&texture)) || !texture)
        return false;
    texture->GetDesc(&desc);
    texture->Release();
    return true;
}

std::atomic<unsigned> g_renderTransferProbeCount{ 0 };

void AfxProbeTextureTransfer(
    void* caller, const char* operation,
    ID3D11Resource* destination, ID3D11Resource* source,
    UINT destinationX, UINT destinationY, const D3D11_BOX* sourceBox) {
    if(!Filmmaker::MvmDebugLog_Active()
        || !Filmmaker::RenderSupersample_ViewportAdjustmentActive()) return;
    D3D11_TEXTURE2D_DESC destinationDesc = {}, sourceDesc = {};
    if(!AfxGetTextureDesc(destination, destinationDesc)
        || !AfxGetTextureDesc(source, sourceDesc)) return;
    const bool touchesCapture =
        (AfxIsScaledSceneTarget(destinationDesc)
            && destinationDesc.Format == (DXGI_FORMAT)27 && destinationDesc.SampleDesc.Count == 8)
        || (AfxIsScaledSceneTarget(sourceDesc)
            && sourceDesc.Format == (DXGI_FORMAT)27 && sourceDesc.SampleDesc.Count == 8);
    if(!touchesCapture) return;
    const unsigned event = g_renderTransferProbeCount.fetch_add(1, std::memory_order_relaxed);
    if(event >= 128) return;
    const UINT left = sourceBox ? sourceBox->left : 0;
    const UINT top = sourceBox ? sourceBox->top : 0;
    const UINT right = sourceBox ? sourceBox->right : sourceDesc.Width;
    const UINT bottom = sourceBox ? sourceBox->bottom : sourceDesc.Height;
    Filmmaker::MvmDebugLog_LinefAlways("render.raster.transfer",
        "event=%u op=%s caller=%s src=%ux%u fmt=%d samples=%u box=%u,%u..%u,%u "
        "dst=%ux%u fmt=%d samples=%u at=%u,%u",
        event, operation, AfxDescribeCodeAddress(caller).c_str(),
        sourceDesc.Width, sourceDesc.Height, (int)sourceDesc.Format,
        sourceDesc.SampleDesc.Count, left, top, right, bottom,
        destinationDesc.Width, destinationDesc.Height, (int)destinationDesc.Format,
        destinationDesc.SampleDesc.Count, destinationX, destinationY);
}

void AfxProbeGpuWork(
    ID3D11DeviceContext* context, void* caller, const char* operation,
    UINT arg0, UINT arg1, UINT arg2, UINT arg3) {
    if(!Filmmaker::MvmDebugLog_Active()
        || !Filmmaker::RenderSupersample_ViewportAdjustmentActive()) return;

    D3D11_TEXTURE2D_DESC target = {};
    if(!AfxGetBoundRenderTargetDesc(context, target) || !AfxIsScaledSceneTarget(target)) return;
    // The recorder's before-UI texture was measured as DXGI format 27, 8x MSAA. Other enlarged
    // resources are intermediate colour/depth targets and would exhaust this one-frame probe.
    if(target.Format != (DXGI_FORMAT)27 || target.SampleDesc.Count != 8) return;

    const unsigned event = g_renderGpuWorkProbeCount.fetch_add(1, std::memory_order_relaxed);
    if(event >= 512) return;

    if(event == 0 && 0 == strcmp(operation, "Draw") && arg0 == 3)
        AfxProbeCompositeInputs(context);

    D3D11_VIEWPORT vp = {};
    UINT numViewports = 1;
    context->RSGetViewports(&numViewports, &vp);
    D3D11_RECT scissor = {};
    UINT numScissors = 1;
    context->RSGetScissorRects(&numScissors, &scissor);
    Filmmaker::MvmDebugLog_LinefAlways("render.raster.work",
        "event=%u op=%s caller=%s args=%u,%u,%u,%u target=%ux%u "
        "vp=%.2f,%.2f %.2fx%.2f sc=%ld,%ld..%ld,%ld",
        event, operation, AfxDescribeCodeAddress(caller).c_str(),
        arg0, arg1, arg2, arg3, target.Width, target.Height,
        vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height,
        scissor.left, scissor.top, scissor.right, scissor.bottom);
}

} // namespace

void MaybeCaptureSmokeDepth() {
    if(auto pDeviceContext = g_RenderCommands.RenderThread_GetContext()) {
        if (g_bDetectedSmoke && g_pSmokeDepthStencilView) {
            // CaptureSmokeDepth handles unbinding/rebinding the bound DSV safely via OMSetRenderTargets.
            g_DepthCompositor.CaptureSmokeDepth(pDeviceContext, g_pSmokeDepthStencilView);
            g_pSmokeDepthStencilView = nullptr;
            g_bDetectedSmoke = false;
        }
    }
}

typedef void (STDMETHODCALLTYPE * ClearRenderTargetView_t)( ID3D11DeviceContext * This,
    _In_  ID3D11RenderTargetView *pRenderTargetView,
    _In_  const FLOAT ColorRGBA[4]);

ClearRenderTargetView_t g_Old_ClearRenderTargetView = nullptr;

// mirv_streams clear override (upstream advancedfx): one clear of the next scene target.
bool g_ClearRenderTargetView_ClearOverride = false;
float g_ClearRenderTargetView_ClearOverrideColor[4]={0.0f,0.0f,0.0f,0.0f};

// The green clear is deliberately identity-scoped. During an extra pass the clear happens before
// the pre-UI callback updates `g_BeforeUiRT`, so that pointer still names the previous pass. The
// scene target is the first depth-bound RTV recorded for the CURRENT pass by `New_OMSetRenderTargets`
// (`g_pCurrentRenderTargetView`); smoke, post-processing, Panorama, and the swapchain each use
// other resources and must keep their own clear colours. If no current scene target has been
// observed yet, declining to substitute is safer than painting a utility/backbuffer target.
bool AfxPlayersOnlyGreenMatchesSceneTarget(ID3D11RenderTargetView* candidate) {
	if (!candidate) return false;
	ID3D11RenderTargetView* sceneView = g_pCurrentRenderTargetView
		? g_pCurrentRenderTargetView
		: g_BeforeUiRT;
	if (!sceneView) return false;
	ID3D11Resource* candidateResource = nullptr;
	ID3D11Resource* sceneResource = nullptr;
	candidate->GetResource(&candidateResource);
	sceneView->GetResource(&sceneResource);
	const bool same = candidateResource && sceneResource && candidateResource == sceneResource;
	if (Filmmaker::MvmDebugLog_Active()) {
		static std::atomic<unsigned> s_logged{0};
		const unsigned event = s_logged.fetch_add(1, std::memory_order_relaxed);
		if (event < 32)
			Filmmaker::MvmDebugLog_LinefAlways("render.playersonlygreen.clear",
				"ordinal=%d candidate=%p scene=%p match=%d",
				g_RenderCommands.RenderThread_PassOrdinal(),
				(void*)candidateResource, (void*)sceneResource, same ? 1 : 0);
	}
	if (candidateResource) candidateResource->Release();
	if (sceneResource) sceneResource->Release();
	return same;
}

void STDMETHODCALLTYPE New_ClearRenderTargetView( ID3D11DeviceContext * This,
    _In_  ID3D11RenderTargetView *pRenderTargetView,
    _In_  const FLOAT ColorRGBA[4]) {
	// The main view's first clear after its BeforeClear callback: this context renders the scene.
	if (g_iDraw == 0) {
		if (g_BeforeUiRT) {
			g_BeforeUiRT->Release();
			g_BeforeUiRT = nullptr;
		}
		g_RenderCommands.RenderThread_SetContext(This);
		g_iDraw = 1;
	}
	if (g_ClearRenderTargetView_ClearOverride) {
		g_ClearRenderTargetView_ClearOverride = false;
		g_Old_ClearRenderTargetView(This, pRenderTargetView, g_ClearRenderTargetView_ClearOverrideColor);
		return;
	}
	if (This && pRenderTargetView
		&& This->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
		&& g_RenderCommands.CurrentThreadIsRenderThread()
		&& !g_bInOwnDraw) {
		g_RenderCommands.RenderThread_EnsureCommands();
		if (Filmmaker::RenderPlayersOnlyGreen_RenderActive()
			&& AfxPlayersOnlyGreenMatchesSceneTarget(pRenderTargetView)) {
			float key[4] = {};
			Filmmaker::RenderPlayersOnlyGreen_KeyColor(key);
			g_Old_ClearRenderTargetView(This, pRenderTargetView, key);
			return;
		}
	}
	 g_Old_ClearRenderTargetView(This, pRenderTargetView, ColorRGBA);
}

void STDMETHODCALLTYPE New_ClearDepthStencilView( ID3D11DeviceContext * This,
    _In_  ID3D11DepthStencilView *pDepthStencilView,
    _In_  UINT ClearFlags,
    _In_  FLOAT Depth,
    _In_  UINT8 Stencil) {

    if (
        This->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
        && g_RenderCommands.CurrentThreadIsRenderThread()
        && !g_bInOwnDraw
    ) {
        g_RenderCommands.RenderThread_EnsureCommands();
        MaybeCaptureSmokeDepth();
    }

    g_Old_ClearDepthStencilView(This, pDepthStencilView, ClearFlags, Depth, Stencil);
}


typedef void (STDMETHODCALLTYPE * OMSetRenderTargets_t)( ID3D11DeviceContext * This,
            /* [annotation] */ 
            _In_range_( 0, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT )  UINT NumViews,
            /* [annotation] */ 
            _In_reads_opt_(NumViews)  ID3D11RenderTargetView *const *ppRenderTargetViews,
            /* [annotation] */ 
            _In_opt_  ID3D11DepthStencilView *pDepthStencilView);

OMSetRenderTargets_t g_Old_OMSetRenderTargets = nullptr;

// Target identity trace for the Players Only / Green extra pass.  The scene renderer binds a
// chain of MSAA/intermediate/resolve targets before the recorder's pre-UI boundary; a pointer
// captured at one boundary is not evidence that the clear reached the resource sampled by the
// stream.  Record the bounded bind sequence once per pass so the live repaired-demo run can show
// exactly which resource is depth-bound, which is later resolved, and which one is captured.
namespace {
// One-shot readback probe used only while mvm_debug is active.  The green pass deliberately
// renders through the engine's HDR scene target before the recorder's RGBA8 resolve; sampling
// both resources at the same boundary tells us whether a later post-process is reintroducing the
// beauty frame or whether the material policy never reached the scene colour target.  This is
// bounded to the first two captures of each pass and never runs on the normal path.
void AfxPlayersOnlyGreen_ProbePixel(ID3D11DeviceContext* context,
    ID3D11Texture2D* texture, const char* label) {
    if (!context || !texture || !label || !Filmmaker::MvmDebugLog_Active()) return;
    // Readback is deliberately diagnostic-only and bounded per extra pass.  A capture callback
    // can fire for every frame; without this guard the staging allocation would turn mvm_debug
    // into a frame-rate dependent performance hit.
    static std::atomic<int> s_probeOrdinal{-1};
    static std::atomic<unsigned> s_probeCount{0};
    const int ordinal = g_RenderCommands.RenderThread_PassOrdinal();
    if (s_probeOrdinal.exchange(ordinal, std::memory_order_relaxed) != ordinal)
        s_probeCount.store(0, std::memory_order_relaxed);
    if (s_probeCount.fetch_add(1, std::memory_order_relaxed) >= 8) return;
    D3D11_TEXTURE2D_DESC source = {};
    texture->GetDesc(&source);
    if (source.Width == 0 || source.Height == 0 || source.SampleDesc.Count == 0) return;

    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    if (!device) return;

    D3D11_TEXTURE2D_DESC resolved = source;
    resolved.BindFlags = 0;
    resolved.CPUAccessFlags = 0;
    resolved.MiscFlags = 0;
    resolved.MipLevels = 1;
    resolved.SampleDesc.Count = 1;
    resolved.SampleDesc.Quality = 0;
    // Typeless scene colour is resolved as float; the recorder's RGBA8 target is resolved as
    // UNORM.  Other utility targets are intentionally ignored by this diagnostic.
    DXGI_FORMAT sampleFormat = DXGI_FORMAT_UNKNOWN;
    bool hdr = false;
    if (source.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS
        || source.Format == DXGI_FORMAT_R8G8B8A8_UNORM
        || source.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
        sampleFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        resolved.Format = sampleFormat;
    } else if (source.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS
        || source.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        sampleFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
        resolved.Format = sampleFormat;
        hdr = true;
    } else {
        device->Release();
        return;
    }

    ID3D11Texture2D* resolvedTexture = nullptr;
    if (FAILED(device->CreateTexture2D(&resolved, nullptr, &resolvedTexture)) || !resolvedTexture) {
        device->Release();
        return;
    }
    D3D11_TEXTURE2D_DESC stagingDesc = resolved;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(device->CreateTexture2D(&stagingDesc, nullptr, &staging)) || !staging) {
        resolvedTexture->Release();
        device->Release();
        return;
    }
    if (source.SampleDesc.Count > 1)
        context->ResolveSubresource(resolvedTexture, 0, texture, 0, sampleFormat);
    else
        context->CopyResource(resolvedTexture, texture);
    context->CopyResource(staging, resolvedTexture);

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
        const UINT xs[3] = {0, source.Width / 2, source.Width > 0 ? source.Width - 1 : 0};
        const UINT ys[3] = {0, source.Height / 2, source.Height > 0 ? source.Height - 1 : 0};
        float samples[3][4] = {};
        for (int i = 0; i < 3; ++i) {
            const unsigned char* row = (const unsigned char*)mapped.pData + ys[i] * mapped.RowPitch;
            if (hdr) {
                const uint16_t* pixel = (const uint16_t*)(row + xs[i] * sizeof(uint16_t) * 4);
                // Keep the diagnostic scalar simple and robust: log the raw half-float bits;
                // conversion is unnecessary for distinguishing green from a beauty sample.
                samples[i][0] = (float)pixel[0]; samples[i][1] = (float)pixel[1];
                samples[i][2] = (float)pixel[2]; samples[i][3] = (float)pixel[3];
            } else {
                const unsigned char* pixel = row + xs[i] * 4;
                samples[i][0] = (float)pixel[0]; samples[i][1] = (float)pixel[1];
                samples[i][2] = (float)pixel[2]; samples[i][3] = (float)pixel[3];
            }
        }
        Filmmaker::MvmDebugLog_LinefAlways("render.playersonlygreen.pixel",
            "label=%s fmt=%d samples=%u p0=(%.0f,%.0f,%.0f,%.0f) p1=(%.0f,%.0f,%.0f,%.0f) p2=(%.0f,%.0f,%.0f,%.0f)",
            label, (int)source.Format, source.SampleDesc.Count,
            samples[0][0], samples[0][1], samples[0][2], samples[0][3],
            samples[1][0], samples[1][1], samples[1][2], samples[1][3],
            samples[2][0], samples[2][1], samples[2][2], samples[2][3]);
        context->Unmap(staging, 0);
    }
    staging->Release();
    resolvedTexture->Release();
    device->Release();
}

void AfxPlayersOnlyGreen_NoteTargetBind(UINT numViews,
    ID3D11RenderTargetView* const* renderTargetViews,
    ID3D11DepthStencilView* depthStencilView) {
    if (!Filmmaker::RenderPlayersOnlyGreen_RenderActive()
        || !Filmmaker::MvmDebugLog_Active()
        || !renderTargetViews || numViews == 0 || !renderTargetViews[0]) return;

    static std::atomic<int> s_lastOrdinal{-1};
    static std::atomic<unsigned> s_event{0};
    const int ordinal = g_RenderCommands.RenderThread_PassOrdinal();
    int previous = s_lastOrdinal.exchange(ordinal, std::memory_order_relaxed);
    if (previous != ordinal) s_event.store(0, std::memory_order_relaxed);
    const unsigned event = s_event.fetch_add(1, std::memory_order_relaxed);
    if (event >= 96) return;

    ID3D11Resource* colorResource = nullptr;
    renderTargetViews[0]->GetResource(&colorResource);
    ID3D11Resource* depthResource = nullptr;
    if (depthStencilView) depthStencilView->GetResource(&depthResource);
    D3D11_TEXTURE2D_DESC colorDesc = {};
    D3D11_TEXTURE2D_DESC depthDesc = {};
    ID3D11Texture2D* colorTexture = nullptr;
    ID3D11Texture2D* depthTexture = nullptr;
    if (colorResource && SUCCEEDED(colorResource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&colorTexture)))
        colorTexture->GetDesc(&colorDesc);
    if (depthResource && SUCCEEDED(depthResource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&depthTexture)))
        depthTexture->GetDesc(&depthDesc);
    Filmmaker::MvmDebugLog_LinefAlways("render.playersonlygreen.target",
        "ordinal=%d event=%u rtv=%p color=%p %ux%u fmt=%d samples=%u dsv=%p depth=%p depthFmt=%d depthSamples=%u",
        ordinal, event, (void*)renderTargetViews[0], (void*)colorResource,
        colorDesc.Width, colorDesc.Height, (int)colorDesc.Format, colorDesc.SampleDesc.Count,
        (void*)depthStencilView, (void*)depthResource, (int)depthDesc.Format,
        depthDesc.SampleDesc.Count);
    if (colorTexture) colorTexture->Release();
    if (depthTexture) depthTexture->Release();
    if (colorResource) colorResource->Release();
    if (depthResource) depthResource->Release();
}
} // namespace

void STDMETHODCALLTYPE New_OMSetRenderTargets( ID3D11DeviceContext * This,
            /* [annotation] */ 
            _In_range_( 0, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT )  UINT NumViews,
            /* [annotation] */ 
            _In_reads_opt_(NumViews)  ID3D11RenderTargetView *const *ppRenderTargetViews,
            /* [annotation] */
            _In_opt_  ID3D11DepthStencilView *pDepthStencilView) {
    if(NumViews >= 1 && ppRenderTargetViews && ppRenderTargetViews[0])
        AfxProbeScaledTargetBind(This, ppRenderTargetViews[0], _ReturnAddress());

    AfxPlayersOnlyGreen_NoteTargetBind(NumViews, ppRenderTargetViews, pDepthStencilView);

    // The native shadow renderer may bind its depth atlas on a different context than the
    // immediate scene context. The probe is armed/log-gated and only observes COM descriptors,
    // so let it see every context while leaving the product path unchanged.
    if (!g_bInOwnDraw) {
        if (Filmmaker::ShadowMapProbe_Armed())
            Filmmaker::ShadowMapProbe_NoteRenderTargets(
                This, NumViews, ppRenderTargetViews, pDepthStencilView);
        if (Filmmaker::CustomShadowAtlas_Active() || Filmmaker::CustomShadowAtlas_FillBorrow())
            Filmmaker::CustomShadowAtlas_NoteRenderTargets(
                This, NumViews, ppRenderTargetViews, pDepthStencilView);
    }

    if (
        This->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
        && g_RenderCommands.CurrentThreadIsRenderThread()
        && !g_bInOwnDraw
    ) {
        if (NumViews >= 1) {         
            if (g_iDraw == 1 && pDepthStencilView && ppRenderTargetViews && ppRenderTargetViews[0]) {
                g_iDraw = 2;
                g_pCurrentDepthStencilView = pDepthStencilView;
                g_pCurrentRenderTargetView = ppRenderTargetViews[0];
                g_pRedrawRenderTargetView = g_pCurrentRenderTargetView;
                g_pRedrawDepthStencilView = g_pCurrentDepthStencilView;
            }
            else if (g_iDraw == 2 && pDepthStencilView == nullptr && ppRenderTargetViews && ppRenderTargetViews[0] && ppRenderTargetViews[0] == g_pRedrawRenderTargetView) {
                g_iDraw = 3;

                g_bInOwnDraw = true;

                UINT numViewPorts = 1;
                This->RSGetViewports(&numViewPorts, &g_ViewPort);
                Filmmaker::g_worldViewport = { g_ViewPort.Width, g_ViewPort.Height };
                if (g_worldBandMax > 0.f) {
                    g_ViewPort.MinDepth = 0.f;
                    g_ViewPort.MaxDepth = g_worldBandMax;
                }

                g_CampathDrawer.OnRenderThread_Draw(This, &g_ViewPort, g_pRedrawRenderTargetView, g_pRedrawDepthStencilView);

                g_bInOwnDraw = false;
            }
            // A later pass bound a depth buffer again -- that is CS2 drawing the VIEWMODEL. Re-arm
            // so the draw runs once more when that pass ends, putting the pivot marker on top of
            // the gun it is annotating. Only while the marker is the frame's sole content, and
            // strictly ADDITIVE: the draw above already happened, so the worst case if no such
            // pass exists is exactly today's behaviour.
            // ...but NOT once the scaled-preview blit has run. After that point the frame has
            // already been shrunk into the preview rect, so anything drawn into the scene lands in
            // full-screen coordinates ON TOP of the Config panel -- which showed up as a second
            // marker sitting over the sliders.
            else if (g_iDraw == 3 && pDepthStencilView && ppRenderTargetViews && ppRenderTargetViews[0]
                && g_CampathDrawer.WantsLateRedraw() && !AfxViewportScaler::BlitRanThisPresent()) {
                // ...and NOT once the frame has crossed the BeforeUi boundary. Every depth-bound
                // pass after that point is Panorama, not the viewmodel, and a redraw there is
                // exactly the orb-over-the-Config-panel bug. See g_BeforeUiFiredThisPresent.
                if (Filmmaker::MvmDebugLog_Active()) {
                    // Throttled: this branch runs once or twice per frame while the marker is up.
                    static unsigned s_throttle = 0;
                    if ((s_throttle++ % 30) == 0) {
                        UINT nvp = 1; D3D11_VIEWPORT vp = {};
                        This->RSGetViewports(&nvp, &vp);
                        Filmmaker::MvmDebugLog_Linef("pivot.redraw",
                            "rearm=%s beforeUiFired=%d rt=%p dsv=%p vp=%.0fx%.0f",
                            g_BeforeUiFiredThisPresent ? "SUPPRESSED(ui-pass)" : "accepted",
                            g_BeforeUiFiredThisPresent ? 1 : 0,
                            (void*)ppRenderTargetViews[0], (void*)pDepthStencilView,
                            vp.Width, vp.Height);
                    }
                }
                if (!g_BeforeUiFiredThisPresent) {
                    g_iDraw = 2;
                    g_pRedrawRenderTargetView = ppRenderTargetViews[0];
                    g_pRedrawDepthStencilView = pDepthStencilView;
                }
            }
        }
        if(g_bDetectSmoke2 && pDepthStencilView) {
            g_bDetectSmoke2 = false;
            g_bDetectedSmoke = true;
            g_pSmokeDepthStencilView = pDepthStencilView;
        }
    }

    Filmmaker::PixelStateLayer::OnSetRenderTargets(This, NumViews, ppRenderTargetViews, pDepthStencilView);
    g_Old_OMSetRenderTargets(This, NumViews, ppRenderTargetViews, pDepthStencilView);
}

void STDMETHODCALLTYPE New_OMSetBlendState( ID3D11DeviceContext * This,
    /* [annotation] */ 
    _In_opt_  ID3D11BlendState *pBlendState,
    /* [annotation] */ 
    _In_opt_  const FLOAT BlendFactor[ 4 ],
    /* [annotation] */ 
    _In_  UINT SampleMask) {

    Filmmaker::PixelStateLayer::OnSetBlendState(This, pBlendState, BlendFactor, SampleMask);
    if(g_NoDraw.OnOMSetBlendState(This,pBlendState,BlendFactor,SampleMask))
        g_Old_OMSetBlendState(This,pBlendState,BlendFactor,SampleMask);
}

void STDMETHODCALLTYPE New_OMSetDepthStencilState(  ID3D11DeviceContext * This, 
    /* [annotation] */ 
    _In_opt_  ID3D11DepthStencilState *pDepthStencilState,
    /* [annotation] */ 
    _In_  UINT StencilRef) {

    if(g_NoDraw.OnOMSetDepthStencilState(This,pDepthStencilState,StencilRef))
        g_Old_OMSetDepthStencilState(This,pDepthStencilState,StencilRef);
}

class IRenderThreadCallback abstract {
public:
    virtual void OnCallback(void) abstract = 0;
};

typedef HRESULT (STDMETHODCALLTYPE * Present_t)( void * This,
            /* [in] */ UINT SyncInterval,
            /* [in] */ UINT Flags);

Present_t g_OldPresent = nullptr;

HRESULT STDMETHODCALLTYPE New_Present( void * This,
            /* [in] */ UINT SyncInterval,
            /* [in] */ UINT Flags);

void Before_Present();
void After_Present();
            
class CAfxRenderCallbackUpdateBuffers : public IRenderThreadCallback
{
public:
    CAfxRenderCallbackUpdateBuffers()
    {
    }

    virtual void OnCallback(void) {
        if(g_RenderCommands.RenderThread_FrameBegun()) {
            Before_Present();

            if(g_bExpectPresent && g_pSwapChain) {
                RenderProgressScope progress(RenderPhase::EnginePresent);
                g_Present_LastResult = g_OldPresent(g_pSwapChain, g_Present_LastSyncInterval, g_Present_LastPresentFlags);
                NoteCompletedPresent(g_Present_LastResult, g_Present_LastPresentFlags);
            }

            After_Present();
        }

        // A pass window ended: advance the in-stream pass ordinal BEFORE the next dequeue,
        // which re-anchors it from the object's engine-side tag when one is available.
        g_RenderCommands.RenderThread_AdvancePassOrdinal();
        g_RenderCommands.RenderThread_BeginFrame();
        delete this;
    }
private:
};

// SMOKE WINDOW RE PROBE (mvm_debug only). Everything CS2 draws between its "ClearSmokeTargets (4)"
// and "ClearSmokeTargets" layers is its smoke pass. The depth captured above comes from
// write_smoke_depth_water_reflection -- the WATER-REFLECTION view's smoke, not the main view's --
// so this logs which pixel shaders run in the window and which targets they write, to find the
// main-view smoke coverage. One line per unique shader+target signature, capped.
static bool g_bSmokeWindow = false;
// Whether this frame keeps CS2's smoke absorbance: the Environment uses it, and depth of field blurs a
// smoke at its own distance with it. Decided once per frame when the smoke window opens.
static bool g_bSmokeAbsorbanceWanted = false;
static void SmokeWindowProbe(ID3D11DeviceContext* ctx, const char* shaderName) {
    if (!g_bSmokeWindow || !Filmmaker::MvmDebugLog_Active() || !ctx) return;
    static std::set<std::string> seen;
    if (seen.size() >= 64) return;
    ID3D11RenderTargetView* rtv[4] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ctx->OMGetRenderTargets(4, rtv, &dsv);
    char sig[1024];
    int n = _snprintf_s(sig, sizeof(sig), _TRUNCATE, "ps=%s", shaderName && *shaderName ? shaderName : "(unnamed)");
    for (int i = 0; i < 4; ++i) {
        if (!rtv[i]) continue;
        ID3D11Resource* res = nullptr; rtv[i]->GetResource(&res);
        D3D11_TEXTURE2D_DESC d{};
        if (res) { ID3D11Texture2D* t = nullptr; if (SUCCEEDED(res->QueryInterface(&t)) && t) { t->GetDesc(&d); t->Release(); } res->Release(); }
        n += _snprintf_s(sig + n, sizeof(sig) - n, _TRUNCATE, " rt%d=%ux%u/fmt%d/ms%u", i, d.Width, d.Height, (int)d.Format, d.SampleDesc.Count);
        rtv[i]->Release();
    }
    if (dsv) {
        ID3D11Resource* res = nullptr; dsv->GetResource(&res);
        D3D11_TEXTURE2D_DESC d{};
        if (res) { ID3D11Texture2D* t = nullptr; if (SUCCEEDED(res->QueryInterface(&t)) && t) { t->GetDesc(&d); t->Release(); } res->Release(); }
        n += _snprintf_s(sig + n, sizeof(sig) - n, _TRUNCATE, " dsv=%ux%u/fmt%d/ms%u", d.Width, d.Height, (int)d.Format, d.SampleDesc.Count);
        dsv->Release();
    }
    if (seen.insert(sig).second)
        Filmmaker::MvmDebugLog_LinefAlways("smoke.window", "%s", sig);
}

// CS2 SMOKE COVERAGE FOR THE ENVIRONMENT (ReShade is not involved).
//
// CS2 renders smoke and its other transparents with moment-based OIT. Inside the smoke window,
// mboit_mixed_combine writes the full-resolution zeroth moment -- the total absorbance of every
// transparent in front of each opaque surface -- into an R32 target (smoke_volume itself runs at a
// quarter of that). exp(-b0) is how much of a surface is still visible, which is exactly what the
// environment needs to keep snow, wetness, props and rain from showing through a smoke. The
// water-reflection smoke depth above is a DIFFERENT view and cannot be used for this.
class CSmokeAbsorbanceCapture {
public:
    // Called for every pixel shader set inside the smoke window: keep the LAST full-width R32 target.
    // The full-res particle pass binds one before the quarter-res smoke is combined in; the combine
    // (mboit_mixed_combine) is the last full-width R32 write of the window, so the last one wins.
    void Note(ID3D11DeviceContext* ctx, const char* shader) {
        // Other R32 targets in this window include depth and intermediate moments. They
        // cannot be substituted for the completed zeroth moment, even at the same size.
        if (!shader) return;
        ID3D11RenderTargetView* rtv[3] = {};
        ctx->OMGetRenderTargets(3, rtv, nullptr);
        // Without a smoke nothing is combined in, and the full-size moments the wire fences and glass
        // were drawn into are already complete. Those are bound as R32, RG32, RGBA32 and nothing else is.
        const auto formatOf = [](ID3D11RenderTargetView* view) {
            D3D11_RENDER_TARGET_VIEW_DESC vd{};
            if (view) view->GetDesc(&vd);
            return vd.Format;
        };
        const bool moments = formatOf(rtv[0]) == DXGI_FORMAT_R32_FLOAT && formatOf(rtv[1]) == DXGI_FORMAT_R32G32_FLOAT
            && formatOf(rtv[2]) == DXGI_FORMAT_R32G32B32A32_FLOAT;
        ID3D11Resource* res = nullptr;
        if (rtv[0] && (moments || !strcmp(shader, "mboit_mixed_combine.vfx_ps"))) rtv[0]->GetResource(&res);
        for (ID3D11RenderTargetView* view : rtv)
            if (view) view->Release();
        if (!res) return;
        ID3D11Texture2D* tex = nullptr;
        res->QueryInterface(&tex);
        res->Release();
        if (!tex) return;
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        const bool r32 = d.Format == DXGI_FORMAT_R32_TYPELESS || d.Format == DXGI_FORMAT_R32_FLOAT;
        if (!r32 || d.SampleDesc.Count != 1 || d.ArraySize != 1 || d.Width < m_sourceWidth) { tex->Release(); return; }
        if (m_source) m_source->Release();
        m_source = tex;
        m_sourceWidth = d.Width;
    }
    // After the smoke window: copy what the window produced, then forget the engine's texture.
    void Capture(ID3D11DeviceContext* ctx) {
        m_has = false;
        if (!m_source) return;
        D3D11_TEXTURE2D_DESC d{};
        m_source->GetDesc(&d);
        if (!m_copy || m_desc.Width != d.Width || m_desc.Height != d.Height || m_desc.Format != d.Format) {
            Reset();
            ID3D11Device* device = nullptr;
            ctx->GetDevice(&device);
            if (device) {
                D3D11_TEXTURE2D_DESC c = d;
                c.Usage = D3D11_USAGE_DEFAULT;
                c.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                c.CPUAccessFlags = 0;
                c.MiscFlags = 0;
                c.MipLevels = 1;
                D3D11_SHADER_RESOURCE_VIEW_DESC v{};
                v.Format = DXGI_FORMAT_R32_FLOAT;
                v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                v.Texture2D.MipLevels = 1;
                if (SUCCEEDED(device->CreateTexture2D(&c, nullptr, &m_copy)))
                    device->CreateShaderResourceView(m_copy, &v, &m_view);
                device->Release();
                m_desc = d;
            }
        }
        if (m_copy && m_view) {
            ctx->CopyResource(m_copy, m_source);
            m_has = true;
            m_idleFrames = 0;
        }
        m_source->Release();
        m_source = nullptr;
        m_sourceWidth = 0;
    }
    ID3D11ShaderResourceView* Get(UINT& width, UINT& height) const {
        if (!m_has || !m_view) { width = height = 0; return nullptr; }
        width = m_desc.Width;
        height = m_desc.Height;
        return m_view;
    }
    void BeginWindow() {
        m_has = false;
        if (m_source) { m_source->Release(); m_source = nullptr; m_sourceWidth = 0; }
    }
    void OnEndFrame() {
        const bool used = m_has;
        m_has = false;
        if (m_source) { m_source->Release(); m_source = nullptr; m_sourceWidth = 0; }
        if (used) {
            m_idleFrames = 0;
        } else if (m_copy || m_view) {
            if (++m_idleFrames >= 120) Reset();
        }
    }
    void Reset() {
        m_has = false;
        m_idleFrames = 0;
        if (m_view) { m_view->Release(); m_view = nullptr; }
        if (m_copy) { m_copy->Release(); m_copy = nullptr; }
    }
private:
    ID3D11Texture2D* m_source = nullptr;
    UINT m_sourceWidth = 0;
    ID3D11Texture2D* m_copy = nullptr;
    ID3D11ShaderResourceView* m_view = nullptr;
    D3D11_TEXTURE2D_DESC m_desc{};
    unsigned m_idleFrames = 0;
    bool m_has = false;
} g_SmokeAbsorbance;

static void ResetSmokeAbsorbance() {
    g_SmokeAbsorbance.OnEndFrame();
    g_SmokeAbsorbance.Reset();
}

static void EnvironmentSmokeHandoff() {
    UINT width = 0, height = 0;
    ID3D11ShaderResourceView* view = g_SmokeAbsorbance.Get(width, height);
    // An empty current entity snapshot cannot inherit transparency from an old cloud
    // or unrelated particles in the OIT buffer. Never retain the previous handoff.
    if (g_EnvironmentFrame.smokes.empty()) view = nullptr;
    Filmmaker::Environment::SetSmokeAbsorbance(view, width, height);
}

// ============================================================================
// SourceMVM DXR 1.1 Replacement Lighting Renderer Bridge (Phases 0..4)
// Zero-cost when mirv_rt mode is off (single relaxed atomic check on hot hooks).
// ============================================================================
static std::atomic<bool> g_RtActive{false};
static bool g_RtSyncARanThisPresent = false;
static bool g_RtTonemapRanThisPresent = false;
static bool g_RtTonemapInterceptedThisPresent = false;
static ID3D11Texture2D* g_RtSyncASceneColor = nullptr;
static ID3D11Texture2D* g_RtSyncASceneDepth = nullptr;
static std::weak_ptr<const Filmmaker::Environment::OcclusionMesh> g_RtLoadedOcclusion;
static Filmmaker::RtLighting::RtFloat4x4 g_RtPrevViewProj{};
static Filmmaker::RtLighting::RtFloat4x4 g_RtPrevInvViewProj{};
static Filmmaker::Environment::Vec3 g_RtPrevCameraPos{};
static bool g_RtHasPrevViewProj = false;
static Filmmaker::RtLighting::RtFloat4x4 g_RtCurrViewProj{};
static Filmmaker::RtLighting::RtFloat4x4 g_RtCurrInvViewProj{};
static Filmmaker::Environment::Vec3 g_RtCurrCameraPos{};
static bool g_RtHasCurrViewProj = false;
static uint32_t g_RtFrameIndex = 0;
static double g_RtPrevRenderTime = 0.0;
static bool g_RtHasPrevRenderTime = false;
static std::chrono::steady_clock::time_point g_RtPrevWallClock{};
static bool g_RtHasPrevWallClock = false;
static UINT g_RtLastW = 0;
static UINT g_RtLastH = 0;
static UINT g_RtLastMsaa = 1u;
static std::atomic<bool> g_RtResizePending{false};
static std::atomic<UINT> g_RtPendingResizeW{0};
static std::atomic<UINT> g_RtPendingResizeH{0};
static float g_RtWorldBandMax = 0.95f;

// Double-buffered zero-stall capture of CS2's separate-FOV viewmodel inverse projection
// (`PerViewConstantBuffer_t::g_matProjectionToWorld` at byte offset 64, tagged on the VS by
// `Environment::NoteViewmodelShader`). CS2 stores it column_major (`EnvironmentShaders.h:90`),
// so we transpose it into a `row_major RtFloat4x4`. The readback arrives frames late, so it is kept
// in the drawing camera's axes and turned by the current camera for `RtLightingFrameParams::vmInvViewProj`.
static constexpr GUID kRtEnvViewmodelSlotTag = {0xd488e68a, 0xca19, 0x493b, {0x90, 0x0c, 0x8c, 0x8b, 0xdc, 0x39, 0x53, 0x13}};
static ID3D11Buffer* g_RtVmReadback[2] = {nullptr, nullptr};
static bool g_RtVmReadbackWritten[2] = {false, false};
static Filmmaker::RtLighting::RtCameraBasis g_RtVmReadbackBasis[2]{};
static int g_RtVmWriteSlot = 0;
static bool g_RtVmCapturedThisPresent = false;
static Filmmaker::RtLighting::RtFloat4x4 g_RtVmViewFromClip{};
static Filmmaker::RtLighting::RtFloat4x4 g_RtPrevVmViewFromClip{};
static bool g_RtHasVmInvViewProj = false;
static bool g_RtHasPrevVmViewFromClip = false;
static Filmmaker::RtLighting::RtWeaponPose g_RtPrevWeaponPose{};
static bool g_RtVmPoseContinuous = false;
static uint64_t g_RtPrevHeldWeapon = 0; // Frame::heldWeapon of that pose, 0 when there is none

static void AfxRtReleaseVmReadbacks() {
    for (int i = 0; i < 2; ++i) {
        if (g_RtVmReadback[i]) { g_RtVmReadback[i]->Release(); g_RtVmReadback[i] = nullptr; }
        g_RtVmReadbackWritten[i] = false;
    }
    g_RtVmCapturedThisPresent = false;
    g_RtHasVmInvViewProj = false;
    g_RtHasPrevVmViewFromClip = false;
}

// The camera axes of a frame: from its matrices, or from its angles when they cannot be inverted.
static Filmmaker::RtLighting::RtCameraBasis AfxRtCameraBasis(const Filmmaker::Environment::Frame& f) {
    using namespace Filmmaker::Environment;
    const Matrix vp = f.hasWorldToClip ? f.worldToClip : ViewProjection(f.camera, f.angles, f.projection);
    Matrix invVp{};
    Vec3 fwd{}, right{}, up{};
    bool basisOk = false;
    if (Inverse(vp, invVp)) {
        const Matrix invView = Multiply(invVp, f.projection);
        const Vec3 eye = Transform(invView, {0.f, 0.f, 0.f});
        right = Normalize(Transform(invView, {1.f, 0.f, 0.f}) - eye);
        up = Normalize(Transform(invView, {0.f, 1.f, 0.f}) - eye);
        fwd = Normalize(Transform(invView, {0.f, 0.f, -1.f}) - eye);
        basisOk = Finite(right) && Finite(up) && Finite(fwd);
    }
    if (!basisOk) CameraBasis(f.angles, fwd, right, up);
    return {{right.x, right.y, right.z}, {up.x, up.y, up.z}, {fwd.x, fwd.y, fwd.z}};
}

static void AfxRtObserveViewmodelMatrix(ID3D11DeviceContext* ctx) {
    if (!ctx || g_RtVmCapturedThisPresent || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
    D3D11_VIEWPORT vp{};
    UINT vpCount = 1u;
    ctx->RSGetViewports(&vpCount, &vp);
    if (vpCount != 1u || vp.Width < 256.f || vp.Height < 256.f ||
        vp.MinDepth != 0.f || std::fabs(vp.MaxDepth - 0.1f) > 1e-5f)
        return;

    ID3D11VertexShader* vs = nullptr;
    ctx->VSGetShader(&vs, nullptr, nullptr);
    if (!vs) return;
    UINT slot = ~0u;
    UINT slotSize = sizeof(slot);
    const HRESULT hrTag = vs->GetPrivateData(kRtEnvViewmodelSlotTag, &slotSize, &slot);
    vs->Release();
    if (FAILED(hrTag) || slotSize != sizeof(slot) || slot >= 14u) return;

    ID3D11Buffer* cb = nullptr;
    ctx->VSGetConstantBuffers(slot, 1u, &cb);
    if (!cb) return;
    D3D11_BUFFER_DESC bd{};
    cb->GetDesc(&bd);
    if (bd.ByteWidth < 128u || bd.ByteWidth > 65536u) { cb->Release(); return; }

    const int wi = g_RtVmWriteSlot & 1;
    if (!g_RtVmReadback[wi]) {
        ID3D11Device* dev = nullptr;
        ctx->GetDevice(&dev);
        if (dev) {
            D3D11_BUFFER_DESC cpu{};
            cpu.ByteWidth = 64u;
            cpu.Usage = D3D11_USAGE_STAGING;
            cpu.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            dev->CreateBuffer(&cpu, nullptr, &g_RtVmReadback[wi]);
            dev->Release();
        }
    }
    if (g_RtVmReadback[wi]) {
        D3D11_BOX box{64u, 0u, 0u, 128u, 1u, 1u};
        ctx->CopySubresourceRegion(g_RtVmReadback[wi], 0u, 0u, 0u, 0u, cb, 0u, &box);
        g_RtVmReadbackBasis[wi] = AfxRtCameraBasis(g_EnvironmentFrame);
        g_RtVmReadbackWritten[wi] = true;
        g_RtVmCapturedThisPresent = true;
        if (Filmmaker::MvmDebugLog_Active()) {
            static ULONGLONG s_lastVmLog = 0;
            const ULONGLONG now = GetTickCount64();
            if (now - s_lastVmLog > 3000) {
                s_lastVmLog = now;
                Filmmaker::MvmDebugLog_LinefAlways("rt.viewmodel.capture",
                    "captured=1 slot=%u syncADone=%d beforeUi=%d vp=%.0fx%.0f",
                    slot, int(g_RtSyncARanThisPresent), int(g_BeforeUiFiredThisPresent), vp.Width, vp.Height);
            }
        }
    }
    cb->Release();
}

static void AfxRtPollViewmodelReadback(ID3D11DeviceContext* ctx) {
    if (!ctx) return;
    const int ri = (g_RtVmWriteSlot ^ 1) & 1;
    if (!g_RtVmReadback[ri] || !g_RtVmReadbackWritten[ri]) return;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(ctx->Map(g_RtVmReadback[ri], 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
        const float* raw = static_cast<const float*>(mapped.pData);
        Filmmaker::RtLighting::RtFloat4x4 vmInv{};
        bool ok = true;
        // Transpose CS2 column_major g_matProjectionToWorld -> row_major RtFloat4x4.
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                const float v = raw[c * 4 + r];
                if (!std::isfinite(v)) ok = false;
                vmInv.m[r][c] = v;
            }
        }
        ctx->Unmap(g_RtVmReadback[ri], 0u);
        g_RtVmReadbackWritten[ri] = false;
        if (ok && Filmmaker::RtLighting::RtViewmodelViewFromClip(vmInv, g_RtVmReadbackBasis[ri], g_RtVmViewFromClip))
            g_RtHasVmInvViewProj = true;
    }
}

static void AfxRtReleaseSyncATargets() {
    if (g_RtSyncASceneColor) { g_RtSyncASceneColor->Release(); g_RtSyncASceneColor = nullptr; }
    if (g_RtSyncASceneDepth) { g_RtSyncASceneDepth->Release(); g_RtSyncASceneDepth = nullptr; }
}

static void AfxRtResetBridgeState(bool deviceChanged, UINT newW, UINT newH) {
    g_RtPendingResizeW.store(newW, std::memory_order_release);
    g_RtPendingResizeH.store(newH, std::memory_order_release);
    g_RtResizePending.store(true, std::memory_order_release);
    AfxRtReleaseSyncATargets();
    if (deviceChanged) {
        g_RtLastW = 0;
        g_RtLastH = 0;
        g_RtLastMsaa = 1u;
        g_RtHasPrevViewProj = false;
        g_RtHasCurrViewProj = false;
        g_RtHasPrevRenderTime = false;
        g_RtHasPrevWallClock = false;
        AfxRtReleaseVmReadbacks();
        g_RtLoadedOcclusion.reset();
        g_RtSyncARanThisPresent = false;
        g_RtTonemapRanThisPresent = false;
        g_RtTonemapInterceptedThisPresent = false;
        return;
    }
    // Same-device window/settings resize: if we are on the D3D11 render thread, drain DX12
    // and resize RT targets immediately so no stale shared handles survive across ResizeBuffers.
    auto& pipe = Filmmaker::RtLighting::RtLightingPipeline::Instance();
    if (pipe.IsInitialized() && newW > 0u && newH > 0u && g_RenderCommands.CurrentThreadIsRenderThread()) {
        const bool wasOwn = g_bInOwnDraw;
        g_bInOwnDraw = true;
        pipe.OnResize(newW, newH);
        g_bInOwnDraw = wasOwn;
        g_RtLastW = newW;
        g_RtLastH = newH;
        g_RtHasPrevViewProj = false;
        g_RtHasCurrViewProj = false;
    } else {
        g_RtLastW = 0;
        g_RtLastH = 0;
        g_RtLastMsaa = 1u;
        g_RtHasPrevViewProj = false;
        g_RtHasCurrViewProj = false;
    }
}

static std::wstring AfxRtResolveShaderDir() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&AfxRtResolveShaderDir), &self) || !self)
        return {};
    wchar_t modulePath[32768];
    const DWORD len = GetModuleFileNameW(self, modulePath, static_cast<DWORD>(std::size(modulePath)));
    if (len == 0 || len >= std::size(modulePath)) return {};
    std::wstring dir(modulePath, len);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    dir.resize(slash + 1);
    dir += L"rt_shaders";
    return dir;
}

static ID3D11Texture2D* AfxRtUnwrapTexture2D(ID3D11View* view) {
    if (!view) return nullptr;
    ID3D11Resource* res = nullptr;
    view->GetResource(&res);
    if (!res) return nullptr;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex))))
        tex = nullptr;
    res->Release();
    return tex;
}

static void AfxRtEnsureInitializedAndBeginFrame(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Filmmaker::Environment::Frame& f) {
    if (!dev || !ctx) return;
    auto& pipe = Filmmaker::RtLighting::RtLightingPipeline::Instance();
    if (!pipe.IsActive()) {
        // #283: Even when mode == Off, drain queued map unload / shader reload immediately on the
        // render thread so old map BLAS/texture VRAM is released BEFORE CS2 loads the next map.
        if (pipe.IsInitialized()) {
            if (!f.occlusion) g_RtLoadedOcclusion.reset();
            const bool wasOwnOff = g_bInOwnDraw;
            g_bInOwnDraw = true;
            Filmmaker::RtLighting::RtLightingFrameParams offParams{};
            offParams.renderDims = {g_RtLastW > 0u ? g_RtLastW : 1920u, g_RtLastH > 0u ? g_RtLastH : 1080u, 0u, 0u};
            pipe.OnBeginFrame(dev, ctx, offParams, 1u, 0u);
            g_bInOwnDraw = wasOwnOff;
        }
        return;
    }

    const bool wasOwn = g_bInOwnDraw;
    g_bInOwnDraw = true;
    if (!pipe.IsInitialized()) {
        const std::wstring shaderDir = AfxRtResolveShaderDir();
        pipe.Initialize(dev, shaderDir.empty() ? nullptr : shaderDir.c_str());
    }

    const bool resizePending = g_RtResizePending.exchange(false, std::memory_order_acq_rel);
    UINT w = 0, h = 0;
    UINT msaaCount = 1u, msaaQuality = 0u;
    // After a swapchain resize, g_pCurrentDepthStencilView may still hold the pre-resize DSV
    // pointer until the first OMSetRenderTargets of the new frame; read swapchain dims instead.
    if (!resizePending) {
        if (ID3D11Texture2D* depthTex = AfxRtUnwrapTexture2D(g_pCurrentDepthStencilView)) {
            D3D11_TEXTURE2D_DESC dd{};
            depthTex->GetDesc(&dd);
            if (dd.Width > 0 && dd.Height > 0) {
                w = dd.Width;
                h = dd.Height;
            }
            msaaCount = dd.SampleDesc.Count > 0 ? dd.SampleDesc.Count : 1u;
            msaaQuality = dd.SampleDesc.Quality;
            depthTex->Release();
        }
    } else {
        g_RtHasPrevViewProj = false;
    }
    if ((w == 0 || h == 0) && g_pSwapChain) {
        ID3D11Texture2D* back = nullptr;
        if (SUCCEEDED(g_pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back))) && back) {
            D3D11_TEXTURE2D_DESC bd{};
            back->GetDesc(&bd);
            w = bd.Width;
            h = bd.Height;
            back->Release();
        }
    }
    if (w == 0 || h == 0) {
        const UINT pw = g_RtPendingResizeW.load(std::memory_order_acquire);
        const UINT ph = g_RtPendingResizeH.load(std::memory_order_acquire);
        w = pw > 0 ? pw : (g_ViewPort.Width > 0 ? UINT(g_ViewPort.Width) : 1920u);
        h = ph > 0 ? ph : (g_ViewPort.Height > 0 ? UINT(g_ViewPort.Height) : 1080u);
    }
    if (resizePending || w != g_RtLastW || h != g_RtLastH || msaaCount != g_RtLastMsaa) {
        pipe.OnResize(w, h);
        g_RtLastW = w;
        g_RtLastH = h;
        g_RtLastMsaa = msaaCount;
        g_RtHasPrevViewProj = false;
    }

    // #283: Do NOT call pipe.OnMapLoaded() directly here! RunMainThreadFrame already queues
    // pendingOcclusionLoad so pipe.OnBeginFrame() drains pendingMapUnload FIRST and then calls
    // OnMapLoaded() strictly ONCE (preventing a back-to-back double BLAS build on map switch!).
    if (!f.occlusion) {
        g_RtLoadedOcclusion.reset();
        g_RtHasPrevViewProj = false;
    } else if (g_RtLoadedOcclusion.lock().get() != f.occlusion.get()) {
        g_RtLoadedOcclusion = f.occlusion;
        g_RtHasPrevViewProj = false;
    }

    using namespace Filmmaker::Environment;
    AfxRtPollViewmodelReadback(ctx);
    Matrix vp = f.hasWorldToClip ? f.worldToClip : ViewProjection(f.camera, f.angles, f.projection);
    Matrix invVp{};
    const bool hasInv = Inverse(vp, invVp);
    const bool reversed = Transform(f.projection, {0.f, 0.f, -10000000.f}).z < 0.5f;
    const bool vpIsWorldBand = Filmmaker::IsWorldDepthBand(g_ViewPort.MinDepth, g_ViewPort.MaxDepth);
    float minD = 0.f;
    float maxD = vpIsWorldBand ? g_ViewPort.MaxDepth : ((g_worldBandMax > 0.f) ? g_worldBandMax : g_RtWorldBandMax);
    if (maxD <= minD || maxD >= 0.9999f) { minD = 0.f; maxD = 0.95f; }

    const Filmmaker::RtLighting::RtCameraBasis basis = AfxRtCameraBasis(f);
    const Vec3 right{basis.right.x, basis.right.y, basis.right.z};
    const Vec3 up{basis.up.x, basis.up.y, basis.up.z};
    const Vec3 fwd{basis.forward.x, basis.forward.y, basis.forward.z};
    float tanHalfFovY = 1.0f;
    if (std::fabs(f.projection[5]) > 1e-4f)
        tanHalfFovY = 1.0f / std::fabs(f.projection[5]);
    const float aspect = (h > 0) ? (float(w) / float(h)) : (16.0f / 9.0f);

    float dt = 1.0f / 60.0f;
    if (g_RtHasPrevRenderTime) {
        const double deltaT = f.time - g_RtPrevRenderTime;
        if (std::fabs(deltaT) <= 1e-6) {
            dt = 0.0f; // Demo paused: freezes sim dt and unlocks pausedStatic fast paths
        } else if (deltaT > 0.0 && deltaT < 0.25) {
            dt = float(deltaT);
        }
    }
    g_RtPrevRenderTime = f.time;
    g_RtHasPrevRenderTime = true;
    const auto wallNow = std::chrono::steady_clock::now();
    float realDt = 1.0f / 60.0f;
    if (g_RtHasPrevWallClock) {
        realDt = std::clamp(std::chrono::duration<float>(wallNow - g_RtPrevWallClock).count(), 1.0f / 240.0f, 0.25f);
    }
    g_RtPrevWallClock = wallNow;
    g_RtHasPrevWallClock = true;

    Filmmaker::RtLighting::RtLightingFrameParams p{};
    std::memcpy(p.viewProj.m, vp.data(), sizeof(p.viewProj.m));
    if (hasInv) std::memcpy(p.invViewProj.m, invVp.data(), sizeof(p.invViewProj.m));
    if (g_RtHasPrevViewProj) {
        p.prevViewProj = g_RtPrevViewProj;
        p.prevInvViewProj = g_RtPrevInvViewProj;
        p.prevCameraPosAndDt = {g_RtPrevCameraPos.x, g_RtPrevCameraPos.y, g_RtPrevCameraPos.z, dt};
    } else {
        p.prevViewProj = p.viewProj;
        p.prevInvViewProj = p.invViewProj;
        p.prevCameraPosAndDt = {f.camera.x, f.camera.y, f.camera.z, dt};
    }
    // The weapon's own movement in the camera since last frame: recoil, bob and sway.
    Filmmaker::RtLighting::RtFloat4x4 prevVmViewFromClip = g_RtPrevVmViewFromClip;
    if (f.heldWeapon != 0) {
        const Vec3 fromEye = f.heldWeaponPos - f.camera;
        const Filmmaker::RtLighting::RtWeaponPose pose = Filmmaker::RtLighting::RtWeaponPoseInView(
            {fromEye.x, fromEye.y, fromEye.z}, f.heldWeaponQuat, basis);
        const bool carried = g_RtPrevHeldWeapon == f.heldWeapon &&
            Filmmaker::RtLighting::RtCarryWithWeapon(prevVmViewFromClip, g_RtPrevWeaponPose, pose);
        if (Filmmaker::MvmDebugLog_Active()) {
            static ULONGLONG s_lastPoseLog = 0;
            const ULONGLONG now = GetTickCount64();
            if (now - s_lastPoseLog >= 40) {
                s_lastPoseLog = now;
                Filmmaker::MvmDebugLog_LinefAlways("rt.viewmodel.pose",
                    "frame=%u carried=%d yaw=%.2f view=(%.3f %.3f %.3f) moved=(%.4f %.4f %.4f) fwd=(%.4f %.4f %.4f)",
                    g_RtFrameIndex, int(carried), f.angles.y, pose.pos[0], pose.pos[1], pose.pos[2],
                    pose.pos[0] - g_RtPrevWeaponPose.pos[0], pose.pos[1] - g_RtPrevWeaponPose.pos[1],
                    pose.pos[2] - g_RtPrevWeaponPose.pos[2], pose.axes[0][0], pose.axes[1][0], pose.axes[2][0]);
            }
        }
        g_RtPrevWeaponPose = pose;
    }
    g_RtVmPoseContinuous = Filmmaker::RtLighting::RtSameViewmodelPoseStream(
        g_RtPrevHeldWeapon, f.heldWeapon, g_RtHasPrevViewProj, g_RtHasPrevVmViewFromClip, g_RtHasVmInvViewProj);
    g_RtPrevHeldWeapon = f.heldWeapon;
    if (g_RtHasVmInvViewProj) {
        p.vmInvViewProj =Filmmaker::RtLighting::RtViewmodelClipToWorld(g_RtVmViewFromClip, basis);
        Matrix vmInvMat{};
        std::memcpy(vmInvMat.data(), p.vmInvViewProj.m, sizeof(p.vmInvViewProj.m));
        Matrix vmVpMat{};
        if (Inverse(vmInvMat, vmVpMat)) {
            Filmmaker::RtLighting::RtFloat4x4 currVmVp{};
            std::memcpy(currVmVp.m, vmVpMat.data(), sizeof(currVmVp.m));
            // The weapon is attached to the camera, so last frame's projection is turned by THIS frame's
            // axes. With last frame's axes every camera turn would read as the weapon sliding across the
            // screen, and the denoisers would blend the wrong pixels of it.
            p.prevVmViewProj = currVmVp;
            if (g_RtHasPrevVmViewFromClip) {
                const Filmmaker::RtLighting::RtFloat4x4 prevInv =
                    Filmmaker::RtLighting::RtViewmodelClipToWorld(prevVmViewFromClip, basis);
                Matrix prevInvMat{};
                std::memcpy(prevInvMat.data(), prevInv.m, sizeof(prevInv.m));
                Matrix prevVpMat{};
                if (Inverse(prevInvMat, prevVpMat))
                    std::memcpy(p.prevVmViewProj.m, prevVpMat.data(), sizeof(p.prevVmViewProj.m));
            }
            g_RtPrevVmViewFromClip = g_RtVmViewFromClip;
            g_RtHasPrevVmViewFromClip = true;
        } else {
            p.prevVmViewProj = p.prevViewProj;
        }
    } else {
        p.vmInvViewProj = p.invViewProj;
        p.prevVmViewProj = p.prevViewProj;
    }
    p.cameraPosAndTime = {f.camera.x, f.camera.y, f.camera.z, float(f.time)};
    p.cameraForwardAndFov = {fwd.x, fwd.y, fwd.z, tanHalfFovY};
    p.cameraRightAndAspect = {right.x, right.y, right.z, aspect};
    p.cameraUpAndNear = {up.x, up.y, up.z, 7.0f};
    p.depthParams = {minD, (std::max)(maxD - minD, 1e-4f), reversed ? 1.0f : 0.0f, 0.1f};
    p.renderDims = {w, h, g_RtFrameIndex++, 0u};

    const int passOrd = g_RenderCommands.RenderThread_PassOrdinal();
    pipe.SetPassOrdinal(passOrd > 0 ? static_cast<uint32_t>(passOrd) : 0u);
    pipe.SetWallClockDt(realDt);
    pipe.OnBeginFrame(dev, ctx, p, msaaCount, msaaQuality);
    if (passOrd <= 0) {
        g_RtCurrViewProj = p.viewProj;
        g_RtCurrInvViewProj = p.invViewProj;
        g_RtCurrCameraPos = f.camera;
        g_RtHasCurrViewProj = true;
    }
    g_bInOwnDraw = wasOwn;
}

static void AfxRtSnapshotSyncATargets() {
    AfxRtReleaseSyncATargets();
    g_RtSyncASceneColor = AfxRtUnwrapTexture2D(g_pCurrentRenderTargetView);
    g_RtSyncASceneDepth = AfxRtUnwrapTexture2D(g_pCurrentDepthStencilView);
}

static void AfxRtRunSyncA(ID3D11DeviceContext* ctx) {
    if (!ctx || g_RtSyncARanThisPresent || !g_RtActive.load(std::memory_order_relaxed)) return;
    auto& pipe = Filmmaker::RtLighting::RtLightingPipeline::Instance();
    if (!pipe.IsActive()) return;
    // Prefer the full-res scene targets cached at BeforeMaybeDrawSmoke before MBOIT switches
    // OM bindings to quarter-res scratch targets (#226), falling back to live bindings if unset.
    ID3D11Texture2D* sceneColor = g_RtSyncASceneColor;
    g_RtSyncASceneColor = nullptr;
    if (!sceneColor) sceneColor = AfxRtUnwrapTexture2D(g_pCurrentRenderTargetView);
    ID3D11Texture2D* sceneDepth = g_RtSyncASceneDepth;
    g_RtSyncASceneDepth = nullptr;
    if (!sceneDepth) sceneDepth = AfxRtUnwrapTexture2D(g_pCurrentDepthStencilView);
    uint32_t usedW = 0, usedH = 0;
    uint32_t depthW = 0, depthH = 0;
    uint32_t depthMsaa = g_RtLastMsaa;
    if (sceneDepth) {
        D3D11_TEXTURE2D_DESC dd{};
        sceneDepth->GetDesc(&dd);
        depthW = dd.Width;
        depthH = dd.Height;
        depthMsaa = dd.SampleDesc.Count > 0 ? dd.SampleDesc.Count : 1u;
        const uint32_t vpW = (Filmmaker::g_worldViewport.width > 0.f) ? uint32_t(Filmmaker::g_worldViewport.width + 0.5f) : dd.Width;
        const uint32_t vpH = (Filmmaker::g_worldViewport.height > 0.f) ? uint32_t(Filmmaker::g_worldViewport.height + 0.5f) : dd.Height;
        usedW = (vpW > 0u && vpW <= dd.Width) ? vpW : dd.Width;
        usedH = (vpH > 0u && vpH <= dd.Height) ? vpH : dd.Height;
    }
    const bool wasOwn = g_bInOwnDraw;
    g_bInOwnDraw = true;
    // If CS2 changed internal scene depth resolution or MSAA sample count mid-frame (e.g.
    // settings resolution switch, FSR render-scale toggle, or 1x <-> 4x MSAA change), drain
    // & resize cleanly and skip Sync A on this 1 transition frame so G-Buffer/DX12 never see
    // mismatched target dimensions or sample counts!
    if (depthW > 0u && depthH > 0u && (depthW != g_RtLastW || depthH != g_RtLastH || depthMsaa != g_RtLastMsaa)) {
        pipe.OnResize(depthW, depthH);
        g_RtLastW = depthW;
        g_RtLastH = depthH;
        g_RtLastMsaa = depthMsaa;
        g_RtHasPrevViewProj = false;
        g_RtHasCurrViewProj = false;
        g_bInOwnDraw = wasOwn;
        g_RtSyncARanThisPresent = true;
        if (sceneColor) sceneColor->Release();
        if (sceneDepth) sceneDepth->Release();
        return;
    }
    const bool nativeCompressedHdr = Filmmaker::RtLighting::IsNativePostCompressedHdr();
    // Feed the visible hand, sleeve and weapon vertices straight into the D3D11 velocity
    // pass. This runs before transfer to 12 and does not depend on any other player being visible.
    Filmmaker::Environment::DynamicCasterStream currVm{}, prevVm{};
    std::vector<Filmmaker::RtLighting::RtGBufferDynamicStream> motion;
    if (g_RtVmPoseContinuous && g_RenderCommands.RenderThread_PassOrdinal() <= 0 &&
        Filmmaker::Environment::ViewmodelMotionStreams(currVm, prevVm)) {
        motion.push_back({currVm.buffer, prevVm.buffer, currVm.vertexCount, true});
    }
    if (Filmmaker::MvmDebugLog_Active()) {
        static ULONGLONG lastVmMotionLog = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - lastVmMotionLog >= 1000) {
            lastVmMotionLog = now;
            Filmmaker::MvmDebugLog_Linef("rt.viewmodel.motion", "frame=%u continuous=%d pairedVertices=%u",
                g_RtFrameIndex, int(g_RtVmPoseContinuous), currVm.vertexCount);
        }
    }
    // Lying snow and sand go into the surfaces themselves, so rays light them like any other ground.
    g_EnvironmentFrame.snowSurfacesLit = false;
    {
        // What rays hit gets the same cover, so bounced light and reflections see it too.
        namespace Env = Filmmaker::Environment;
        const auto climate = Env::EffectiveClimate(g_EnvironmentFrame.scene.climate);
        const float snow = g_EnvironmentFrame.active ? climate[Env::CL_snow] : 0.0f;
        const float sand = g_EnvironmentFrame.active ? climate[Env::CL_sand] : 0.0f;
        if (sand > snow)
            pipe.SetGroundCover(climate[Env::CL_sandColorR], climate[Env::CL_sandColorG], climate[Env::CL_sandColorB], sand * 1.4f);
        else
            pipe.SetGroundCover(0.90f, 0.93f, 0.96f, snow * 1.4f);
    }
    pipe.OnBeforeMaybeDrawSmoke(ctx, sceneColor, sceneDepth, nativeCompressedHdr, usedW, usedH, &motion, nullptr,
        [ctx](const Filmmaker::RtLighting::RtGBufferSurfaces& resolved, const Filmmaker::RtLighting::RtLightingFrameParams& frame) {
            Filmmaker::Environment::SnowSurfaceTargets surfaces;
            for (int i = 0; i < Filmmaker::Environment::SnowSurfaceTargets::kCount; ++i) {
                surfaces.rtv[i] = resolved.rtv[i];
                surfaces.srv[i] = resolved.srv[i];
            }
            surfaces.meta = resolved.matMetaNg;
            surfaces.depth = resolved.rawDepth;
            surfaces.depthMin = frame.depthParams.x;
            surfaces.depthMax = frame.depthParams.x + frame.depthParams.y;
            g_EnvironmentFrame.snowSurfacesLit = Filmmaker::Environment::RenderSnowSurfaces(ctx, g_EnvironmentFrame, surfaces);
        });
    g_bInOwnDraw = wasOwn;
    g_RtSyncARanThisPresent = true;
    if (sceneColor) sceneColor->Release();
    if (sceneDepth) sceneDepth->Release();
}

static bool AfxRtTryTonemapIntercept(ID3D11DeviceContext* ctx) {
    if (!ctx || g_RtTonemapInterceptedThisPresent || !g_RtActive.load(std::memory_order_relaxed)) return false;
    auto& pipe = Filmmaker::RtLighting::RtLightingPipeline::Instance();
    if (!pipe.IsActive()) return false;
    if (!g_RtSyncARanThisPresent) AfxRtRunSyncA(ctx);

    // #414: CS2's shipped post_process.vfx_ps binds the resolved 1x Stage-D HDR scene at PS t12
    // (EnvironmentNativeMaterial.cpp:916-924). Probe t12 first, falling back to t0 only if unset.
    ID3D11ShaderResourceView* stageDSrv = nullptr;
    ctx->PSGetShaderResources(12, 1, &stageDSrv);
    ID3D11Texture2D* stageDHdr = AfxRtUnwrapTexture2D(stageDSrv);
    if (stageDSrv) { stageDSrv->Release(); stageDSrv = nullptr; }
    if (!stageDHdr) {
        ctx->PSGetShaderResources(0, 1, &stageDSrv);
        stageDHdr = AfxRtUnwrapTexture2D(stageDSrv);
        if (stageDSrv) { stageDSrv->Release(); stageDSrv = nullptr; }
    }

    UINT sw = 0, sh = 0;
    ID3D11ShaderResourceView* smokeAbsSrv = g_SmokeAbsorbance.Get(sw, sh);
    ID3D11Texture2D* smokeAbs = AfxRtUnwrapTexture2D(smokeAbsSrv);

    const bool wasOwn = g_bInOwnDraw;
    g_bInOwnDraw = true;
    const bool replaced = pipe.OnTonemapIntercept(ctx, stageDHdr, smokeAbs, smokeAbsSrv);
    g_bInOwnDraw = wasOwn;
    if (replaced) {
        g_RtTonemapRanThisPresent = true;
        g_RtTonemapInterceptedThisPresent = true;
    } else if (pipe.EeveeInjectRanThisFrame()) {
        g_RtTonemapInterceptedThisPresent = true;
    }

    if (stageDHdr) stageDHdr->Release();
    if (smokeAbs) smokeAbs->Release();
    return replaced;
}

// #208 / #364 / #366: Drive SourceMVM's existing Environment rain, untouched 2D sim GroundFog,
// and non-RT HeightFog (when Eevee/Hybrid leaves RT Volumetrics off) cleanly on top of the
// RT-rendered backbuffer before Panorama UI. Strips all legacy sky/relight/wetness/coatings
// so the RT lighting, sky, froxels, and PBR wetness stay 100% untouched.
static std::atomic<float> g_RtRequestedRainStrength{0.0f};
void AfxRtSetRequestedRainStrength(float strength) {
    if (!std::isfinite(strength)) strength = 0.0f;
    g_RtRequestedRainStrength.store(std::clamp(strength, 0.0f, 1.0f), std::memory_order_relaxed);
}

static void AfxRenderRtExistingWeatherOverlay(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target) {
    if (!ctx || !target || !g_pCurrentDepthStencilView || !g_EnvironmentFrame.hasWorldToClip) return;
    auto& rtPipe = Filmmaker::RtLighting::RtLightingPipeline::Instance();
    if (!rtPipe.IsActive()) return;

    using namespace Filmmaker::Environment;
    const auto& srcCl = g_EnvironmentFrame.scene.climate;
    const bool envEnabled = g_EnvironmentFrame.active && srcCl[CL_enabled] > 0.5f;
    const bool useEngineRain = rtPipe.UseExistingEngineRain();
    // DXR particles replaces only the rain: snow, ash, sand and the other weather types still come
    // from the engine overlay.
    const bool envHasWeather = g_EnvironmentFrame.active &&
        g_EnvironmentFrame.scene.weather.type > 0 && g_EnvironmentFrame.scene.weather.count > 0 &&
        (useEngineRain || g_EnvironmentFrame.scene.weather.type != kPrecipitationRain);
    const float rtRain = g_RtRequestedRainStrength.load(std::memory_order_relaxed);
    const bool rtWantsRain = useEngineRain && rtRain > 0.001f && rtPipe.IsActive();
    const bool envHasGroundFog = envEnabled && srcCl[CL_groundFog] > 1e-4f;
    const bool envHasNonRtHeightFog = envEnabled && !rtPipe.OwnsHeightFog() && srcCl[CL_fogDensity] > 1e-4f;
    if (!envHasWeather && !rtWantsRain && !envHasGroundFog && !envHasNonRtHeightFog) {
        // The composite below draws the light editor's markers; without it they are drawn here.
        ID3D11Resource* resource = nullptr;
        if (Filmmaker::Relight::LightEditorActive()) target->GetResource(&resource);
        ID3D11Texture2D* texture = nullptr;
        if (resource && SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture)))) {
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            Filmmaker::Relight::DrawLightMarkers(ctx, target, g_EnvironmentFrame.worldToClip.data(), g_EnvironmentFrame.camera,
                                                 float(desc.Width), float(desc.Height));
            texture->Release();
        }
        if (resource) resource->Release();
        return;
    }

    Frame wf = g_EnvironmentFrame;
    wf.relight = {};
    wf.relight.enabled = false;
    wf.proof = {};
    wf.proof.enabled = false;
    wf.scene.objects.clear();
    wf.scene.exposure = 1.0f;
    wf.scene.tint = {1.0f, 1.0f, 1.0f};
    wf.scene.world = DefaultWorldLook();
    wf.nativeLightingPass = false;
    wf.nativeLightingApplied = false;
    wf.nativeSkyApplied = false;

    Climate cl{};
    cl[CL_enabled] = (envHasGroundFog || envHasNonRtHeightFog) ? 1.0f : 0.0f;
    cl[CL_sky] = 0.0f;
    cl[CL_clouds] = 0.0f;
    cl[CL_moon] = 0.0f;
    cl[CL_fogDensity] = 0.0f;
    cl[CL_groundFog] = 0.0f;
    cl[CL_snow] = 0.0f;
    cl[CL_sand] = 0.0f;
    cl[CL_wet] = 0.0f;
    cl[CL_puddles] = 0.0f;
    cl[CL_rainTexture] = 0.0f;
    cl[CL_relight] = 0.0f;
    cl[CL_relighting] = 0.0f;
    cl[CL_sunRelight] = 0.0f;
    cl[CL_worldGi] = 0.0f;
    cl[CL_sceneReflections] = 0.0f;
    cl[CL_gusts] = 0.0f;
    cl[CL_storm] = 0.0f;
    cl[CL_tumbleweeds] = 0.0f;
    cl[CL_bloom] = 0.0f;
    cl[CL_vignette] = 0.0f;
    cl[CL_grain] = 0.0f;
    cl[CL_chromatic] = 0.0f;
    cl[CL_saturation] = 1.0f;
    cl[CL_contrast] = 1.0f;

    if (envHasGroundFog || envHasNonRtHeightFog) {
        cl[CL_sunAzimuth]     = srcCl[CL_sunAzimuth];
        cl[CL_sunElevation]   = srcCl[CL_sunElevation];
        cl[CL_sunPower]       = srcCl[CL_sunPower];
        cl[CL_sunColorR]      = srcCl[CL_sunColorR];
        cl[CL_sunColorG]      = srcCl[CL_sunColorG];
        cl[CL_sunColorB]      = srcCl[CL_sunColorB];
        cl[CL_fogBase]        = srcCl[CL_fogBase];
        cl[CL_shadowRange]    = srcCl[CL_shadowRange];
        cl[CL_shadowBias]     = srcCl[CL_shadowBias];
        cl[CL_shadowSoftness] = srcCl[CL_shadowSoftness];
        cl[CL_scatter]        = srcCl[CL_scatter];
        cl[CL_ambient]        = srcCl[CL_ambient];
    }
    if (envHasGroundFog) {
        for (int i = CL_groundFog; i <= CL_groundFogPushSize; ++i)
            cl.values[i] = srcCl.values[i];
        cl[CL_groundFogShadows] = srcCl[CL_groundFogShadows];
    }
    if (envHasNonRtHeightFog) {
        for (ClimateField f : {CL_fogDensity, CL_fogHeight, CL_fogBase, CL_fogNoise, CL_fogRange,
                               CL_fogStart, CL_localFogRadius, CL_fogX, CL_fogY, CL_fogZ, CL_scatter,
                               CL_lightShafts, CL_fogLightIntensity, CL_alyxFog})
            cl[f] = srcCl[f];
        wf.scene.fogColor = g_EnvironmentFrame.scene.fogColor;
    } else {
        cl[CL_fogDensity] = 0.0f; // zero double-fog when RT Froxels own height fog
    }

    if (envHasWeather) {
        wf.scene.weather = g_EnvironmentFrame.scene.weather;
        cl[CL_particleDetail]  = srcCl[CL_particleDetail];
        cl[CL_turbulence]      = srcCl[CL_turbulence];
        cl[CL_particleOpacity] = srcCl[CL_particleOpacity];
        cl[CL_softness]        = srcCl[CL_softness];
        cl[CL_streak]          = srcCl[CL_streak];
        cl[CL_particleLight]   = srcCl[CL_particleLight];
    } else if (rtWantsRain) {
        auto& w = wf.scene.weather;
        w = {};
        w.type    = kPrecipitationRain;
        w.count   = (std::max)(150, static_cast<int>(std::lround(rtRain * 3600.0f)));
        w.radius  = 900.0f;
        w.height  = 900.0f;
        w.speed   = 650.0f + 350.0f * rtRain;
        w.size    = 1.15f + 0.15f * rtRain;
        w.windX   = 90.0f + 130.0f * rtRain;
        w.windY   = 25.0f + 45.0f * rtRain;
        w.follow  = true;
        w.shelter = true;
        w.color   = {0.65f, 0.74f, 0.86f};
    } else {
        wf.scene.weather = {};
    }
    wf.scene.climate = cl;
    wf.scene.enabled = true;
    wf.active = true;

    const bool wasOwnDraw = g_bInOwnDraw;
    g_bInOwnDraw = true;
    EnvironmentSmokeHandoff();
    {
        RenderProgressScope progress(RenderPhase::Environment);
        if (Filmmaker::Environment::Render(ctx, target, g_pCurrentDepthStencilView, wf,
                g_ViewPort.MinDepth, g_ViewPort.MaxDepth)) {
            Filmmaker::PostPassShared::InvalidateSceneColor();
        }
    }
    g_bInOwnDraw = wasOwnDraw;
}

// The Environment composite (fog, clouds, sky, weather) over the finished world image, once per
// present. It normally runs at BeforeUi on the back buffer. While a sniper scope is up, CS2
// tonemaps into a scratch target and its scope pass draws that scratch into the back buffer
// through the lens mask, vignette and distortion. The composite then runs on the scope pass's
// source instead (AfxCompositeEnvironmentBeforeScope), so the scope covers the fog like it covers
// the world.
static void AfxRenderEnvironmentComposite(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target) {
    g_EnvironmentCompositedThisPresent = true;
    if (!g_EnvironmentFrame.active) {
        // Keep the renderer's idle-release path ticking without copying the scene.
        Filmmaker::Environment::SetSmokeAbsorbance(nullptr, 0, 0);
        Filmmaker::Environment::Render(ctx, target, g_pCurrentDepthStencilView, g_EnvironmentFrame,
            g_ViewPort.MinDepth, g_ViewPort.MaxDepth);
        return;
    }
    const bool wasOwnDraw = g_bInOwnDraw;
    g_bInOwnDraw = true;
    EnvironmentSmokeHandoff();
    auto finishFrame = g_EnvironmentFrame;
    finishFrame.nativeLightingApplied = Filmmaker::Environment::NativeMaterialComposited(finishFrame);
    finishFrame.nativeSkyApplied = Filmmaker::Environment::NativeSkyApplied(finishFrame);
    {
        RenderProgressScope progress(RenderPhase::Environment);
        if (Filmmaker::Environment::Render(ctx, target, g_pCurrentDepthStencilView, finishFrame,
                g_ViewPort.MinDepth, g_ViewPort.MaxDepth))
            Filmmaker::PostPassShared::InvalidateSceneColor();
    }
    g_bInOwnDraw = wasOwnDraw;
}

class CAfxRenderCallbackBeforeMaybeDrawSmoke : public IRenderThreadCallback
{
public:
    CAfxRenderCallbackBeforeMaybeDrawSmoke()
    {
    }

    virtual void OnCallback(void) {
        g_SmokeAbsorbance.BeginWindow(); // resets seeks/multiple views BEFORE any capture
        Filmmaker::Environment::SetSmokeAbsorbance(nullptr, 0, 0);
        g_bSmokeWindow = true;
        g_bSmokeAbsorbanceWanted = g_EnvironmentFrame.active || g_RtActive.load(std::memory_order_relaxed) || Filmmaker::LensFx_DofOn();
        // The opaque world is done and CS2's transparent effects + viewmodel color come next.
        // Cache the full-res main RTV/DSV now (before MBOIT rebinds quarter-res targets), and
        // run Sync A in CAfxRenderCallbackAfterMaybeSmokeDrawn once viewmodel color finishes (#226).
        if (auto ctx = g_RenderCommands.RenderThread_GetContext()) {
            Filmmaker::Environment::CaptureFogBeforeTransparents(ctx);
            if (g_RtActive.load(std::memory_order_relaxed)) {
                AfxRtSnapshotSyncATargets();
                Filmmaker::RtLighting::MarkTranslucentsBegan();
            }
        }
        g_bDetectSmoke =
            (g_bEnableReShade && g_bReShadeCompositeSmoke && g_ReShadeAdvancedfx.IsConnected())
            || g_bCompositeSmoke
        ;
        delete this;
    }
private:
};

class CAfxRenderCallbackAfterMaybeSmokeDrawn : public IRenderThreadCallback
{
public:
    CAfxRenderCallbackAfterMaybeSmokeDrawn()
    {
    }

    virtual void OnCallback(void) {
        MaybeCaptureSmokeDepth();
        if (auto ctx = g_RenderCommands.RenderThread_GetContext()) {
            if (g_bSmokeAbsorbanceWanted)
                g_SmokeAbsorbance.Capture(ctx);
            if (g_RtActive.load(std::memory_order_relaxed) && !g_RtSyncARanThisPresent)
                AfxRtRunSyncA(ctx);
        }
        g_bDetectSmoke = false;
        g_bSmokeWindow = false;
        delete this;
    }
private:
};

// Render-resolution RE instrumentation. Deliberately a small file-local helper rather than a new
// entry point in the (unrelated) cosmetics debug-log module: it only exists to answer one
// question about THIS capture site -- is the texture we capture the swapchain backbuffer, or a
// separate scene render target whose size could be raised independently of the window?
// Change-gated, so an unchanging session logs exactly one line. Runs on the RENDER thread; the
// mvm_debug writer is mutex-guarded and stamps the thread id.
static void AfxRenderCaptureSizeProbe(ID3D11Texture2D* pCaptured) {
    if (!Filmmaker::MvmDebugLog_Active() || !pCaptured) return;

    D3D11_TEXTURE2D_DESC captured = {};
    pCaptured->GetDesc(&captured);

    UINT backW = 0, backH = 0;
    bool sameObject = false;
    if (g_pSwapChain) {
        ID3D11Texture2D* pBack = nullptr;
        if (SUCCEEDED(g_pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&pBack)) && pBack) {
            D3D11_TEXTURE2D_DESC back = {};
            pBack->GetDesc(&back);
            backW = back.Width; backH = back.Height;
            sameObject = (pBack == pCaptured);
            pBack->Release();
        }
    }

    static UINT s_lastSig = 0xFFFFFFFFu;
    const UINT sig = captured.Width * 31u + captured.Height * 17u + backW * 7u + backH
        + (sameObject ? 1u : 0u) + captured.SampleDesc.Count * 3u;
    if (sig == s_lastSig) return;
    s_lastSig = sig;

    Filmmaker::MvmDebugLog_LinefAlways("render.capsize",
        "captured=%ux%u fmt=%d samples=%u | backbuffer=%ux%u | sameObject=%d bind=0x%x usage=%d",
        captured.Width, captured.Height, (int)captured.Format, captured.SampleDesc.Count,
        backW, backH, sameObject ? 1 : 0, captured.BindFlags, (int)captured.Usage);
}

// The frame's camera for the pass compositor: unproject exactly like the Environment renderer,
// with this frame's world-to-clip (render-thread snapshot, shared by every pass of the frame) and
// the world viewport's depth range. Render thread.
static void AfxFillPassFrame(AfxRenderPass::ComposeParams& params) {
    namespace E = Filmmaker::Environment;
    const E::Matrix& worldToClip = g_EnvironmentFrame.worldToClip;
    const E::Matrix& projection = g_EnvironmentFrame.projection;
    E::Matrix inverse;
    if (g_EnvironmentFrame.hasWorldToClip && E::Inverse(worldToClip, inverse)) {
        const E::Matrix inverseView = E::Multiply(inverse, projection);
        const E::Vec3 cam = E::Transform(inverseView, {0, 0, 0});
        const E::Vec3 fwd = E::Normalize(E::Transform(inverseView, {0, 0, -1}) - cam);
        const E::Vec3 rgt = E::Normalize(E::Transform(inverseView, {1, 0, 0}) - cam);
        const E::Vec3 upv = E::Normalize(E::Transform(inverseView, {0, 1, 0}) - cam);
        for (int k = 0; k < 16; ++k) params.invViewProj[k] = inverse[k];
        params.camera[0] = cam.x; params.camera[1] = cam.y; params.camera[2] = cam.z;
        params.forward[0] = fwd.x; params.forward[1] = fwd.y; params.forward[2] = fwd.z;
        params.right[0] = rgt.x; params.right[1] = rgt.y; params.right[2] = rgt.z;
        params.up[0] = upv.x; params.up[1] = upv.y; params.up[2] = upv.z;
        params.reversedDepth = E::Transform(projection, {0, 0, -10000000}).z < .5f;
    }
    params.depthMin = g_ViewPort.MinDepth;
    params.depthMax = g_ViewPort.MaxDepth;
}

// The view the render now at its BeforeUi boundary was drawn through, kept with its World Only depth.
static AfxRenderPass::WorldReferenceView AfxWorldReferenceView() {
    AfxRenderPass::WorldReferenceView view;
    view.valid = g_EnvironmentFrame.hasWorldToClip;
    if (view.valid) for (int k = 0; k < 16; ++k) view.worldToClip[k] = g_EnvironmentFrame.worldToClip[k];
    view.depthMin = g_ViewPort.MinDepth;
    view.depthMax = g_ViewPort.MaxDepth;
    return view;
}

// Render workspace live view of a Depth / Normal pass (AfxStreams_SetLivePassPreview). Written on
// the main thread, read once per presented frame on the render thread.
struct AfxLivePassPreview {
    int type = 0;      // Filmmaker::PassType; 0 (Beauty) = nothing to compose
    int elements = 0;  // Filmmaker::VisibleElements
    float depthNear = 8.0f, depthFar = 4096.0f;
    float keyOut[3] = {0.0f, 1.0f, 0.0f};
};
static std::mutex g_LivePassPreviewMutex;
static AfxLivePassPreview g_LivePassPreview;
static std::atomic<int> g_LivePassPreviewType{0};
// Whether the live view replaces the scene with a Key, Depth or Normal pass this frame. Render thread.
static bool AfxLivePassPreviewShown() {
    if (AfxStreams_IsRcording()) return false;
    return g_LivePassPreviewType.load(std::memory_order_acquire) != (int)Filmmaker::PassType::Beauty;
}
// The green-screen sky (AfxStreams_SetSkyKey). Written on the main thread, read on the render thread.
struct AfxSkyKey { bool on = false, live = false; float keyOut[3] = {0.0f, 1.0f, 0.0f}; };
static std::mutex g_SkyKeyMutex;
static AfxSkyKey g_SkyKey;
static std::atomic<uint8_t> g_SkyKeyFlags{0}; // bit 0 = on, bit 1 = live
// The green-screen sky is drawn now (as AfxRenderSkyKey decides). The Depth and Normal passes are
// worked out from depth, so they are told to paint their sky the background colour as well.
static bool AfxSkyKeyOn() {
    const uint8_t flags = g_SkyKeyFlags.load(std::memory_order_acquire);
    return (flags & 1u) != 0 && ((flags & 2u) != 0 || AfxStreams_IsRcording());
}
// Paints the sky the key colour over the finished world image, in place, before the lens and the
// recorder: the live view and every pass of a render get it. Render thread.
static void AfxRenderSkyKey(ID3D11DeviceContext* pDeviceContext, ID3D11RenderTargetView* pTarget,
    ID3D11Texture2D* pPreTexture = nullptr) {
    if (!AfxSkyKeyOn() || !pTarget) return;
    AfxSkyKey key;
    {
        std::lock_guard<std::mutex> lock(g_SkyKeyMutex);
        key = g_SkyKey;
    }
    if (!key.on || !(key.live || AfxStreams_IsRcording())) return;
    ID3D11Texture2D* texture = pPreTexture;
    bool ownedTexture = false;
    if (!texture) {
        ID3D11Resource* resource = nullptr;
        pTarget->GetResource(&resource);
        if (!resource) return;
        resource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&texture);
        resource->Release();
        if (!texture) return;
        ownedTexture = true;
    }
    AfxRenderPass::ComposeParams params;
    params.mode = (int)Filmmaker::PassType::Beauty;
    params.mask = (int)Filmmaker::PassMask::SkySwap;
    for (int k = 0; k < 3; ++k) params.keyOut[k] = key.keyOut[k];
    AfxFillPassFrame(params);
    const bool ok = AfxRenderPass::ComposeInto(pDeviceContext, texture, g_pCurrentDepthStencilView, params, pTarget);
    if (ok) Filmmaker::PostPassShared::InvalidateSceneColor();
    if (Filmmaker::MvmDebugLog_Active()) {
        static int s_lastOk = -1;
        if ((ok ? 1 : 0) != s_lastOk) {
            s_lastOk = ok ? 1 : 0;
            Filmmaker::MvmDebugLog_LinefAlways("render.skykey", "compose ok=%d key=(%.3f %.3f %.3f) recording=%d hasW2C=%d",
                ok ? 1 : 0, key.keyOut[0], key.keyOut[1], key.keyOut[2], AfxStreams_IsRcording() ? 1 : 0, g_EnvironmentFrame.hasWorldToClip ? 1 : 0);
        }
    }
    if (ownedTexture) texture->Release();
}
// Engine thread: the live view of a Players Only pass needs this frame's World Only depth, so the
// render loop adds one output-less World Only render per frame while it is on (masked one frame
// later; identical while paused).
static std::atomic<bool> g_LiveWorldRefWanted{false};

// Composes the live pass over the scene, after every world addition and before the recorder and
// the scaled preview blit. A recording owns the view (its Main render is the beauty plate), so the
// live pass stands down while one runs.
static void AfxRenderLivePassPreview(ID3D11DeviceContext* pDeviceContext, ID3D11RenderTargetView* pTarget,
    ID3D11Texture2D* pPreTexture = nullptr) {
    if (!pTarget || AfxStreams_IsRcording()) return;
    const int previewType = g_LivePassPreviewType.load(std::memory_order_acquire);
    const bool liveHighlightFast = (previewType == (int)Filmmaker::PassType::Beauty)
        && Filmmaker::RenderPlayerMatte_HighlightEnabled()
        && Filmmaker::RenderPlayerMatte_HasTarget();
    if (previewType == (int)Filmmaker::PassType::Beauty && !liveHighlightFast) return;
    AfxLivePassPreview live;
    {
        std::lock_guard<std::mutex> lock(g_LivePassPreviewMutex);
        live = g_LivePassPreview;
    }
    const bool liveHighlight = (live.type == (int)Filmmaker::PassType::Beauty)
        && Filmmaker::RenderPlayerMatte_HighlightEnabled()
        && Filmmaker::RenderPlayerMatte_HasTarget();
    if (live.type == (int)Filmmaker::PassType::Beauty && !liveHighlight) return;
    ID3D11Texture2D* texture = pPreTexture;
    bool ownedTexture = false;
    if (!texture) {
        ID3D11Resource* resource = nullptr;
        pTarget->GetResource(&resource);
        if (!resource) return;
        resource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&texture);
        resource->Release();
        if (!texture) return;
        ownedTexture = true;
    }
    AfxRenderPass::ComposeParams params;
    if (liveHighlight) {
        params.mode = 5; // Highlight picked player in scene
        params.mask = (int)Filmmaker::PassMask::SinglePlayerDepth;
        params.worldRef = true;
    } else {
        params.mode = live.type;
        params.mask = (int)Filmmaker::PassMaskFor((Filmmaker::VisibleElements)live.elements);
        // Gun only is Main against NoGun in a job; live there is one render, so its viewmodel band.
        if (live.elements == (int)Filmmaker::VisibleElements::OnlyWeapon) params.mask = (int)Filmmaker::PassMask::GunBand;
        // Players Only / Selected Player: masked by depth against the live World Only reference render.
        params.worldRef = live.elements == (int)Filmmaker::VisibleElements::OnlyPlayers
            || live.elements == (int)Filmmaker::VisibleElements::OnlySelectedPlayer;
    }
    float key[4];
    Filmmaker::RenderPlayersOnlyGreen_KeyColor(key);
    params.keyIn[0] = key[0]; params.keyIn[1] = key[1]; params.keyIn[2] = key[2];
    params.keyIn[3] = g_PassKeyTolerance;
    for (int k = 0; k < 3; ++k) params.keyOut[k] = live.keyOut[k];
    params.nearUnits = live.depthNear;
    params.farUnits = live.depthFar;
    AfxFillPassFrame(params);
    params.keySky = AfxSkyKeyOn();
    const bool ok = AfxRenderPass::ComposeInto(pDeviceContext, texture, g_pCurrentDepthStencilView, params, pTarget);
    if (ok) Filmmaker::PostPassShared::InvalidateSceneColor();
    if (Filmmaker::MvmDebugLog_Active()) {
        static int s_lastType = -1, s_lastElements = -1, s_lastOk = -1;
        if (live.type != s_lastType || live.elements != s_lastElements || (ok ? 1 : 0) != s_lastOk) {
            s_lastType = live.type; s_lastElements = live.elements; s_lastOk = ok ? 1 : 0;
            Filmmaker::MvmDebugLog_LinefAlways("render.pass.live",
                "compose type=%d elements=%d mask=%d ok=%d near=%g far=%g hasW2C=%d dsv=%p depthRange=(%.6f %.6f) reversed=%d",
                live.type, live.elements, params.mask, ok ? 1 : 0, live.depthNear, live.depthFar,
                g_EnvironmentFrame.hasWorldToClip ? 1 : 0, (void*)g_pCurrentDepthStencilView,
                params.depthMin, params.depthMax, params.reversedDepth ? 1 : 0);
        }
    }
    if (ownedTexture) texture->Release();
}
// The finished scene target (UI included) into the back buffer, for a present the engine did not ask
// for itself: CS2 resolves its scene target only for its own Present, so at any other moment the back
// buffer still holds the last render the engine finished. No-op when the engine draws into the back
// buffer, or when the two sizes differ (a copy cannot scale it); the debug log says which.
static void AfxSceneToBackBuffer(ID3D11DeviceContext* pDeviceContext, ID3D11Texture2D* pScene) {
    if (!pDeviceContext || !pScene || !g_pSwapChain) return;
    ID3D11Texture2D* pBack = nullptr;
    if (FAILED(g_pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&pBack)) || !pBack) return;
    D3D11_TEXTURE2D_DESC scene = {}, back = {};
    pScene->GetDesc(&scene);
    pBack->GetDesc(&back);
    const bool same = pScene == pBack;
    const bool fits = scene.Width == back.Width && scene.Height == back.Height && back.SampleDesc.Count == 1;
    if (!same && fits) {
        if (scene.SampleDesc.Count > 1) pDeviceContext->ResolveSubresource(pBack, 0, pScene, 0, back.Format);
        else pDeviceContext->CopyResource(pBack, pScene);
    }
    if (Filmmaker::MvmDebugLog_Active()) {
        static UINT s_logged = ~0u;
        const UINT state = (same ? 1u : 0u) | (fits ? 2u : 0u) | (scene.SampleDesc.Count << 4) | ((UINT)scene.Format << 12);
        if (state != s_logged) {
            s_logged = state;
            Filmmaker::MvmDebugLog_LinefAlways("render.worldref", "scene to back buffer: scene=%ux%u fmt=%d samples=%u back=%ux%u fmt=%d same=%d copied=%d",
                scene.Width, scene.Height, (int)scene.Format, scene.SampleDesc.Count,
                back.Width, back.Height, (int)back.Format, same ? 1 : 0, (!same && fits) ? 1 : 0);
        }
    }
    pBack->Release();
}

class CAfxRenderCallbackBeforeClear : public IRenderThreadCallback {
public:
    CAfxRenderCallbackBeforeClear()
    {

    }

    virtual void OnCallback(void) {
        g_iDraw = 0;
        g_worldBandMax = 0.f;
        if(auto pRenderPassCommands = g_RenderCommands.RenderThread_GetCommands()) {
            pRenderPassCommands->OnBeforeClear(); 
        }
        delete this;
    }
private:
};

class CAfxRenderCallbackBeforeUi : public IRenderThreadCallback
{
public:
    CAfxRenderCallbackBeforeUi()
    {

    }

    virtual void OnCallback(void) {
        RenderProgressScope progress(RenderPhase::BeforeUi);
        Filmmaker::PixelStateLayer::Flush(Filmmaker::PixelStateLayer::End::Present);
        // The world + viewmodel are done; everything bound from here on is UI. Mark it before any
        // early-out below so the pivot marker's late redraw sees the boundary even on frames where
        // the context lookup fails.
        g_BeforeUiFiredThisPresent = true;
        // THIS is where the pivot marker's late redraw belongs. It exists to put the marker on top
        // of the gun, and it used to wait for "the next depth-less bind after the viewmodel pass".
        // Measured 2026-09-03 (pivot.redraw / pivot.beforeui probes, ~10k frames with the Config
        // panel open): that next bind is Panorama's FIRST bind essentially every frame -- there is
        // no bind between the viewmodel and the UI for it to catch. So the late draw was never a
        // viewmodel-pass draw; it was a draw-after-the-UI that only looked right when no panel
        // happened to be underneath, and it painted the orb over the Config sliders otherwise.
        //
        // The boundary between "world + viewmodel done" and "UI starts" is exactly this callback,
        // and it runs BEFORE the BeforeUi2 queue below (where the scaled-preview blit lives), so a
        // marker drawn here is also shrunk into the preview with the rest of the scene. The draw
        // itself has depth disabled, so a null DSV is fine (the drawer tolerates it).
        const bool pending = (g_iDraw == 2);
        bool drew = false;
        if (g_CampathDrawer.WantsLateRedraw()) {
            if (auto pCtx = g_RenderCommands.RenderThread_GetContext()) {
                ID3D11RenderTargetView* pRt[1] = { nullptr };
                pCtx->OMGetRenderTargets(1, &pRt[0], nullptr);
                if (pRt[0]) {
                    UINT nvp = 1; D3D11_VIEWPORT vp = {};
                    pCtx->RSGetViewports(&nvp, &vp);
                    g_bInOwnDraw = true;
                    g_CampathDrawer.OnRenderThread_Draw(pCtx, &vp, pRt[0], nullptr);
                    g_bInOwnDraw = false;
                    drew = true;
                    pRt[0]->Release();
                }
            }
        }
        // Whatever happened above, nothing may draw into the scene after this point.
        if (pending) g_iDraw = 3;
        if (Filmmaker::MvmDebugLog_Active()) {
            static unsigned s_throttle = 0;
            if (drew || pending || (s_throttle++ % 60) == 0)
                Filmmaker::MvmDebugLog_Linef("pivot.beforeui",
                    "boundary iDraw=%d pendingArmDropped=%d drewAtBoundary=%d",
                    g_iDraw, pending ? 1 : 0, drew ? 1 : 0);
        }
        if (auto pDeviceContext = g_RenderCommands.RenderThread_GetContext()) {
            // New BeforeUi pass sequence (may run multiple times per present in multipass):
            // advance PostPassShared's pass counter and tick idle RT eviction.
            Filmmaker::PostPassShared::BeginFrame();

            // Pre-tonemap HDR grab: register stateless callback once.
            static bool s_hdrEnvPassRegistered = false;
            if (!s_hdrEnvPassRegistered) {
                s_hdrEnvPassRegistered = true;
                Filmmaker::RenderHdrCapture_SetEnvironmentPass([](ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target, ID3D11Texture2D* source) {
                    auto frame = g_EnvironmentFrame;
                    frame.hdr = true;
                    frame.exporting = true;
                    const bool wasOwnDraw = g_bInOwnDraw;
                    g_bInOwnDraw = true;
                    EnvironmentSmokeHandoff();
                    {
                        RenderProgressScope progress(RenderPhase::Environment);
                        Filmmaker::Environment::Render(ctx, target, g_pCurrentDepthStencilView, frame,
                            g_ViewPort.MinDepth, g_ViewPort.MaxDepth, source);
                    }
                    // The green-screen sky goes into the EXR frames too, after the Environment as in the
                    // 8-bit frame: they are read from the HDR scene target, which the boundary below never touches.
                    AfxRenderSkyKey(ctx, target);
                    g_bInOwnDraw = wasOwnDraw;
                });
            }
            ID3D11RenderTargetView* pRenderTargetViews[1] = {nullptr};
            pDeviceContext->OMGetRenderTargets(1, &pRenderTargetViews[0], nullptr);
            if (pRenderTargetViews[0]) {
                // Unwrap the scene RTV once for the entire BeforeUi sequence instead of 7x GetResource/QI/GetDesc.
                ID3D11Texture2D* pSceneTexture = nullptr;
                D3D11_TEXTURE2D_DESC sceneDesc = {};
                DXGI_FORMAT sceneViewFmt = DXGI_FORMAT_UNKNOWN;
                const bool haveSceneTexture = Filmmaker::PostPassShared::ResolveTargetInfo(
                    pRenderTargetViews[0], &pSceneTexture, sceneDesc, sceneViewFmt);

                // Scene additions must be drawn BEFORE clean movie capture and preview scaling.
                if (g_RtActive.load(std::memory_order_relaxed)) {
                    auto& rtPipe = Filmmaker::RtLighting::RtLightingPipeline::Instance();
                    if (!g_RtSyncARanThisPresent) AfxRtRunSyncA(pDeviceContext);
                    if (!g_RtTonemapInterceptedThisPresent && rtPipe.ReplacesNativeTonemap())
                        AfxRtTryTonemapIntercept(pDeviceContext);
                    const bool rtWasOwn = g_bInOwnDraw;
                    g_bInOwnDraw = true;
                    rtPipe.OnBeforeUi(pDeviceContext);
                    g_bInOwnDraw = rtWasOwn;
                    if (g_RtTonemapRanThisPresent || g_RtTonemapInterceptedThisPresent) {
                        AfxRenderRtExistingWeatherOverlay(pDeviceContext, pRenderTargetViews[0]);
                        g_EnvironmentCompositedThisPresent = true;
                    }
                }
                // Run HDR grab tick AFTER RT Sync B has populated & bound linearHdrExportShared
                // so `mirv_filmmaker render hdrgrab` sees `source=rt_external` on the exact frame!
                Filmmaker::RenderHdrCapture_RenderThread_Tick(pDeviceContext);
                Filmmaker::AutoExposure_RenderThread(pDeviceContext);
                QpcScope environmentCost(g_hookCostAccum.environmentTotal);
                if (!g_EnvironmentCompositedThisPresent)
                    AfxRenderEnvironmentComposite(pDeviceContext, pRenderTargetViews[0]);
                const bool wasOwnDraw = g_bInOwnDraw;
                g_bInOwnDraw = true;
                // The green-screen sky: after every world addition, before the lens and the recorder.
                AfxRenderSkyKey(pDeviceContext, pRenderTargetViews[0], pSceneTexture);
                // Depth of field / bokeh / lens flare: after every world addition, before the recorder
                // and the scaled preview, so it is in the recorded frame and never on the HUD. It is a
                // Beauty effect: a recorded render no Beauty plate reads sits it out, and the live view
                // of a Key, Depth or Normal pass (which replaces the scene below) is built without it,
                // like that pass in a job (CRenderPassCommands::SkipLens / KeepCleanColor).
                auto pLensCommands = g_RenderCommands.RenderThread_GetCommands();
                const bool beautyEffects = !(pLensCommands && pLensCommands->SkipLens) && !AfxLivePassPreviewShown();
                const bool keyPass = Filmmaker::RenderPlayersOnlyGreen_Active();
                using Filmmaker::LensPreview;
                const LensPreview requestedPreview = beautyEffects && !keyPass && !AfxStreams_IsRcording()
                    ? Filmmaker::LensFx_GetPreview() : LensPreview::Picture;
                const bool rainHasWater = beautyEffects && !keyPass && Filmmaker::LensRain_Active();
                const LensPreview preview = requestedPreview == LensPreview::Rain && !rainHasWater
                    ? LensPreview::Picture : requestedPreview;
                const bool rainOnly = preview == LensPreview::Rain;
                const bool picture = preview == LensPreview::Picture;
                const bool lensRuns = beautyEffects && !rainOnly && Filmmaker::LensFx_Active();
                const bool rainRuns = rainHasWater && (rainOnly || picture);
                const bool reshadeRuns = beautyEffects && picture && g_bEnableReShade && g_ReShadeAdvancedfx.IsConnected();
                // Effect Nodes are a Beauty effect too: never on a Key (green screen), Depth or Normal
                // plate, nor on the live view of one.
                const bool nodesRun = beautyEffects && !keyPass && Filmmaker::EffectNodes::Active();
                if (Filmmaker::EffectNodes::Active() && Filmmaker::MvmDebugLog_Active()) {
                    static ULONGLONG s_nodesProbe = 0;
                    const ULONGLONG nowMs = GetTickCount64();
                    if (nowMs - s_nodesProbe > 2000) {
                        s_nodesProbe = nowMs;
                        Filmmaker::MvmDebugLog_Linef("effectnodes", "frame: run=%d beauty=%d key=%d skipLens=%d", nodesRun ? 1 : 0,
                            beautyEffects ? 1 : 0, keyPass ? 1 : 0, (pLensCommands && pLensCommands->SkipLens) ? 1 : 0);
                    }
                }
                // This render also feeds the pass compositor: it reads the scene from before the lens,
                // ReShade and the Effect Nodes. Any one of them changes the scene, so any one needs the copy.
                if ((lensRuns || rainRuns || reshadeRuns || nodesRun) && pLensCommands && pLensCommands->KeepCleanColor && pSceneTexture) {
                    AfxRenderPass::KeepCleanColor(pDeviceContext, pSceneTexture);
                }
                if (lensRuns) {
                    // The smokes in front of the world, so the blur stops at a smoke instead of showing through it.
                    Filmmaker::LensSmoke smoke;
                    smoke.absorbance = g_SmokeAbsorbance.Get(smoke.width, smoke.height);
                    // Below 100% render scale CS2 fills only the top left part of it, as with the depth.
                    const auto smokeUsed = Filmmaker::UsedDepthExtent(smoke.width, smoke.height, Filmmaker::g_worldViewport);
                    smoke.width = (UINT)(smokeUsed.width + .5f);
                    smoke.height = (UINT)(smokeUsed.height + .5f);
                    const auto& smokes = g_EnvironmentFrame.active ? g_EnvironmentFrame.smokes : g_LensSmokes;
                    float spheres[Filmmaker::Lens::kLensMaxSmokes * 4] = {};
                    smoke.count = (int)(std::min)(smokes.size(), (size_t)Filmmaker::Lens::kLensMaxSmokes);
                    for (int i = 0; i < smoke.count; ++i) {
                        spheres[i * 4] = smokes[i].center.x; spheres[i * 4 + 1] = smokes[i].center.y;
                        spheres[i * 4 + 2] = smokes[i].center.z; spheres[i * 4 + 3] = smokes[i].radius;
                    }
                    smoke.spheres = spheres;
                    const auto& eye = g_EnvironmentFrame.camera;
                    smoke.camera[0] = eye.x; smoke.camera[1] = eye.y; smoke.camera[2] = eye.z;
                    smoke.haveCamera = g_EnvironmentFrame.hasWorldToClip
                        && std::isfinite(eye.x) && std::isfinite(eye.y) && std::isfinite(eye.z);
                    // The sun for the flare (LensFxMath.h, "where the sun is drawn"). With the
                    // Environment's sky on, its own sun is the one on screen (CS2's sprite is not
                    // shown under it): its direction, and nothing else. Otherwise the disc CS2 drew
                    // this frame (the locator), and the sky shader's SolarPosition where there was none.
                    Filmmaker::LensSun sun;
                    const auto climate = Filmmaker::Environment::EffectiveClimate(g_EnvironmentFrame.scene.climate);
                    const bool environmentSky = g_EnvironmentFrame.active && climate[Filmmaker::Environment::CL_enabled] > 0.5f
                        && climate[Filmmaker::Environment::CL_sky] > 0.0f;
                    if (environmentSky) {
                        if (g_EnvironmentFrame.relight.hasSun) {
                            const auto d = Filmmaker::Relight::SunDirection(g_EnvironmentFrame.relight.sunAngles);
                            sun.dir[0] = d.x; sun.dir[1] = d.y; sun.dir[2] = d.z;
                            sun.have = true;
                        }
                    } else {
                        sun.have = Filmmaker::SunFx_VisibleSunDirection(sun.dir);
                        sun.located = Filmmaker::LensSunLocator_Wanted();
                    }
                    if (Filmmaker::MvmDebugLog_Active()) {
                        static ULONGLONG s_lastSunLog = 0;
                        const ULONGLONG now = GetTickCount64();
                        if (now - s_lastSunLog >= 2000) {
                            s_lastSunLog = now;
                            Filmmaker::MvmDebugLog_LinefAlways("lens.sun", "environmentSky=%d direction=%d (%.3f %.3f %.3f) located=%d discDraws=%u",
                                environmentSky ? 1 : 0, sun.have ? 1 : 0, sun.dir[0], sun.dir[1], sun.dir[2], sun.located ? 1 : 0,
                                Filmmaker::LensSunLocator_TakeDrawCount());
                        }
                    }
                    // The console green screen (render greenscreen) repaints the scene itself, so its
                    // frame gets no flare: it would paint over the chroma background (LensFx.h, keyPass).
                    if (Filmmaker::LensFx_Render(pDeviceContext, pRenderTargetViews[0], g_pCurrentDepthStencilView,
                            g_EnvironmentFrame.hasWorldToClip ? g_EnvironmentFrame.worldToClip.data() : nullptr,
                            g_ViewPort.MinDepth, g_ViewPort.MaxDepth, smoke, sun, keyPass,
                            pLensCommands && pLensCommands->HoldLensFocus, preview))
                        Filmmaker::PostPassShared::InvalidateSceneColor();
                }
                // On the glass, so after the depth of field (the drops are not part of the world it blurs).
                if (rainRuns) {
                    if (Filmmaker::LensRain_Render(pDeviceContext, pRenderTargetViews[0], rainOnly, g_NativeScopeDrawnThisPresent))
                        Filmmaker::PostPassShared::InvalidateSceneColor();
                }
                // World-space decals & wall media (Text, Logos/Images, Videos on walls, Arrows,
                // Animated ground routes): runs before Effect Nodes / WorldWarp so projected
                // decals participate naturally in node grades and world bending.
                if (Filmmaker::WorldDecals::AnyEnabled()) {
                    const auto& f = g_EnvironmentFrame;
                    float actorFeet[Filmmaker::Environment::Frame::kMaxActors][4] = {};
                    int actN = 0;
                    for (const auto& a : f.actors) {
                        if (actN >= Filmmaker::Environment::Frame::kMaxActors) break;
                        actorFeet[actN][0] = a.origin.x; actorFeet[actN][1] = a.origin.y;
                        actorFeet[actN][2] = a.origin.z; actorFeet[actN][3] = a.radius;
                        ++actN;
                    }
                    // Also merge live player capsules from RenderPlayerMatte so skipPlayers works
                    // even when Environment is turned off.
                    const auto pmSnap = Filmmaker::RenderPlayerMatte_Snapshot();
                    if (pmSnap.hasTarget && actN < Filmmaker::Environment::Frame::kMaxActors) {
                        actorFeet[actN][0] = pmSnap.targetCapsule[0];
                        actorFeet[actN][1] = pmSnap.targetCapsule[1];
                        actorFeet[actN][2] = pmSnap.targetCapsule[2];
                        actorFeet[actN][3] = 24.0f;
                        ++actN;
                    }
                    for (int pi = 0; pi < pmSnap.otherCount && actN < Filmmaker::Environment::Frame::kMaxActors; ++pi) {
                        actorFeet[actN][0] = pmSnap.otherCapsules[pi][0];
                        actorFeet[actN][1] = pmSnap.otherCapsules[pi][1];
                        actorFeet[actN][2] = pmSnap.otherCapsules[pi][2];
                        actorFeet[actN][3] = 24.0f;
                        ++actN;
                    }
                    const float eye[3] = { f.camera.x, f.camera.y, f.camera.z };
                    if (Filmmaker::WorldDecals::Render(pDeviceContext, pRenderTargetViews[0], g_pCurrentDepthStencilView,
                            f.hasWorldToClip ? f.worldToClip.data() : nullptr,
                            f.hasWorldToClip ? f.projection.data() : nullptr,
                            eye, g_ViewPort.MinDepth, g_ViewPort.MaxDepth,
                            actorFeet, actN, f.time, AfxStreams_IsRcording()))
                        Filmmaker::PostPassShared::InvalidateSceneColor();
                }
                // Round heat map: a placement aid painted on the floor after the lens, so it stays
                // sharp. It sits out recordings (the scene objects tab is where it is switched on).
                // Allow one trailing call after disabling so Heatmap::Render releases its GPU resources.
                {
                    static bool s_heatmapWasEnabled = false;
                    const bool heatmapOn = Filmmaker::Heatmap::Enabled();
                    if (heatmapOn || s_heatmapWasEnabled) {
                        s_heatmapWasEnabled = heatmapOn;
                        const auto& f = g_EnvironmentFrame;
                        float feet[Filmmaker::Environment::Frame::kMaxActors * 3] = {};
                        int players = 0;
                        if (heatmapOn) {
                            for (const auto& a : f.actors) {
                                if (players >= Filmmaker::Environment::Frame::kMaxActors) break;
                                feet[players * 3] = a.origin.x; feet[players * 3 + 1] = a.origin.y; feet[players * 3 + 2] = a.origin.z;
                                ++players;
                            }
                        }
                        const float eye[3] = { f.camera.x, f.camera.y, f.camera.z };
                        const bool heatmapRecording = AfxStreams_IsRcording();
                        Filmmaker::Heatmap::Render(pDeviceContext, pRenderTargetViews[0], g_pCurrentDepthStencilView,
                            f.hasWorldToClip ? f.worldToClip.data() : nullptr, f.hasWorldToClip ? f.projection.data() : nullptr,
                            eye, g_ViewPort.MinDepth, g_ViewPort.MaxDepth, feet, players, heatmapRecording);
                        if (heatmapOn && !heatmapRecording)
                            Filmmaker::PostPassShared::InvalidateSceneColor();
                    }
                }
                if (!pLensCommands || !pLensCommands->SkipLens) {
                    const auto& f = g_EnvironmentFrame;
                    const float eye[3] = { f.camera.x, f.camera.y, f.camera.z };
                    const float radP = f.angles.x * 0.0174532925f;
                    const float radY = f.angles.y * 0.0174532925f;
                    const float fwd[3] = { std::cos(radP) * std::cos(radY), std::cos(radP) * std::sin(radY), -std::sin(radP) };
                    if (nodesRun) {
                        AfxRenderPass::WorldReferenceView refView;
                        ID3D11ShaderResourceView* refDepth = AfxRenderPass::WorldDepthReferenceSrv(refView);
                        {
                            // The smokes, so a Player Matte never shows a player through one.
                            const auto& smokes = g_EnvironmentFrame.active ? g_EnvironmentFrame.smokes : g_LensSmokes;
                            float spheres[8 * 4] = {};
                            const int count = (int)(std::min)(smokes.size(), (size_t)8);
                            for (int s = 0; s < count; ++s) {
                                spheres[s * 4] = smokes[s].center.x; spheres[s * 4 + 1] = smokes[s].center.y;
                                spheres[s * 4 + 2] = smokes[s].center.z; spheres[s * 4 + 3] = smokes[s].radius;
                            }
                            Filmmaker::EffectNodes::SetSmokes(spheres, count);
                        }
                        if (Filmmaker::EffectNodes::Render(pDeviceContext, pRenderTargetViews[0], g_pCurrentDepthStencilView,
                                refDepth, refView.worldToClip, refView.depthMin, refView.depthMax,
                                f.hasWorldToClip ? f.worldToClip.data() : nullptr,
                                f.hasWorldToClip ? f.projection.data() : nullptr,
                                eye, fwd, g_ViewPort.MinDepth, g_ViewPort.MaxDepth, f.time,
                                pLensCommands ? pLensCommands->PassOrdinal : -1))
                            Filmmaker::PostPassShared::InvalidateSceneColor();
                    }
                }
                // ReShade: on the finished scene, before the recorder and the scaled preview, so a render
                // gets the look the user set up and the HUD and panels do not. Like the lens it is a Beauty
                // effect, and ReShade runs its effects only once per present: a render no Beauty plate
                // reads must leave them for the one that does.
                if (reshadeRuns && haveSceneTexture) {
                    float zNear = 0.0f;
                    float zFar = 0.0f;
                    // The depth copy draws with the viewport it finds bound. This late in the frame
                    // that can be a leftover small one from an earlier pass, which left the copy black
                    // but for a few pixels; a render job's streams happened to leave a full one.
                    {
                        D3D11_VIEWPORT savedViewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
                        UINT savedViewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
                        pDeviceContext->RSGetViewports(&savedViewportCount, savedViewports);
                        const D3D11_VIEWPORT fullViewport = { 0.0f, 0.0f, (float)sceneDesc.Width, (float)sceneDesc.Height, 0.0f, 1.0f };
                        pDeviceContext->RSSetViewports(1, &fullViewport);
                        g_DepthCompositor.CaptureNormalDepth(pDeviceContext, g_pCurrentDepthStencilView,
                            g_bReShadeCompositeSmoke,
                            CDepthCompositor::DepthTextureType_R32F,
                            ShaderCombo_afx_depth_ps_5_0::AFXDEPTHMODE_0,
                            ShaderCombo_afx_depth_ps_5_0::AFXD24_0,
                            zNear,
                            zFar
                        );
                        if (savedViewportCount > 0) pDeviceContext->RSSetViewports(savedViewportCount, savedViewports);
                    }
                    ID3D11Resource* pDepthResource = g_DepthCompositor.GetDepthTexture(CDepthCompositor::DepthTextureType_R32F);
                    bool reshadeRan = false;
                    {
                        RenderProgressScope progress(RenderPhase::ReShade);
                        reshadeRan = g_ReShadeScenePass.Apply(pDeviceContext, pRenderTargetViews[0],
                            pSceneTexture, sceneDesc, sceneViewFmt, pDepthResource);
                    }
                    if (Filmmaker::MvmDebugLog_Active()) {
                        static int s_lastState = -1;
                        const int state = (reshadeRan ? 1 : 0) + (pDepthResource ? 2 : 0);
                        if (state != s_lastState) {
                            s_lastState = state;
                            Filmmaker::MvmDebugLog_LinefAlways("render.reshade", "scene pass ran=%d depth=%d", reshadeRan ? 1 : 0, pDepthResource ? 1 : 0);
                        }
                    }
                    if (pDepthResource) pDepthResource->Release();
                }
                // Render workspace live Depth / Normal view: last, so it replaces the finished scene.
                AfxRenderLivePassPreview(pDeviceContext, pRenderTargetViews[0], pSceneTexture);
                g_bInOwnDraw = wasOwnDraw;
                // The size a render will come out at, for the Render workspace's readout.
                if (haveSceneTexture) {
                    Filmmaker::RenderResolution_NoteSceneTarget(sceneDesc.Width, sceneDesc.Height);
                    // Read-only resolution RE probe: while mvm_debug is active, observe the texture
                    // at the exact pre-UI boundary even when no recorder stream is armed. The probe
                    // itself is signature-gated, so unchanged dimensions emit only once.
                    if (Filmmaker::MvmDebugLog_Active())
                        AfxRenderCaptureSizeProbe(pSceneTexture);
                }
                if(auto pRenderPassCommands = g_RenderCommands.RenderThread_GetCommands())
                {
                    if(!pRenderPassCommands->BeforeUi.Empty() || !pRenderPassCommands->BeforeUi2.Empty())
                    {
                        const bool rtSuppressSubFrame = g_RtActive.load(std::memory_order_relaxed) &&
                            Filmmaker::RtLighting::RtLightingPipeline::Instance().ShouldSuppressCurrentSubFrameEmission();
                        if(!pRenderPassCommands->BeforeUi.Empty() && pSceneTexture && !rtSuppressSubFrame) {
                            AfxRenderCaptureSizeProbe(pSceneTexture);
                            pRenderPassCommands->OnBeforeUi(pSceneTexture);
                            // EXR jobs: this is exactly one recorded source frame
                            // (the same event the recorder counts), so the HDR
                            // sequence stays in lockstep with the LDR streams.
                            Filmmaker::RenderHdrCapture_OnRecordedFrameBeforeUi(pDeviceContext);
                        }
                        if(!pRenderPassCommands->BeforeUi2.Empty()) {
                            pRenderPassCommands->OnBeforeUi2(pRenderTargetViews[0]);
                        }
                    }
                }
                if (pSceneTexture) pSceneTexture->Release();
                // This render's captures ran: its pre-lens copy must not reach the next render.
                AfxRenderPass::DropCleanColor();
                // Engine-thread stall (demo seek "Demo Skipping"): no BeforeUi2 command was queued
                // for this presented frame, so run the sticky scaled-preview blit directly -- no-op
                // when the queued path already blitted, when no scale is requested, or recording.
                AfxViewportScaler::RenderThread_MaybeFallbackBlit(pRenderTargetViews[0]);
                if(g_BeforeUiRT) g_BeforeUiRT->Release();
                g_BeforeUiRT = pRenderTargetViews[0];
            }
        }
        g_bDetectSmoke = false;
        g_bDetectSmoke2 = false;
        g_bDetectedSmoke = false;
        g_pSmokeDepthStencilView = nullptr;
        delete this;
    }
private:
};

class CAfxRenderCallbackBlockBuffers : public IRenderThreadCallback
{
public:
    CAfxRenderCallbackBlockBuffers(bool bColor, bool bDepth)
    : m_Color(bColor)
    , m_Depth(bDepth)
    {

    }

    virtual void OnCallback(void) {
        if (auto pDeviceContext = g_RenderCommands.RenderThread_GetContext()) {
            g_NoDraw.Block(pDeviceContext, m_Color, m_Depth);
        }
        delete this;        
    }

private:
    bool m_Color;
    bool m_Depth;
};

const size_t g_SoftwareCommandList_QueueCallback_Offset = 142;

bool BlockColorDepth(void* pCRenderContextDx11_SoftwareCommandList, bool bColor, bool bDepth) {
    if (pCRenderContextDx11_SoftwareCommandList) {
        auto fnQueueCallback = (void(__fastcall*)(void* pCRenderContextDx11_SoftwareCommandList, void* pCallback))(*(void***)pCRenderContextDx11_SoftwareCommandList)[g_SoftwareCommandList_QueueCallback_Offset];
        fnQueueCallback(pCRenderContextDx11_SoftwareCommandList, new CAfxRenderCallbackBlockBuffers(bColor, bDepth));
        return true;
    }
    return false;
}

/*
typedef void (STDMETHODCALLTYPE * PSSetShaderResources_t)(ID3D11DeviceContext* This,
    _In_range_(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - 1)  UINT StartSlot,
    _In_range_(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - StartSlot)  UINT NumViews,
    _In_reads_opt_(NumViews)  ID3D11ShaderResourceView* const* ppShaderResourceViews);

PSSetShaderResources_t g_Old_PSSetShaderResources = nullptr;

void STDMETHODCALLTYPE New_PSSetShaderResources(ID3D11DeviceContext* This,
    _In_range_(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - 1)  UINT StartSlot,
    _In_range_(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - StartSlot)  UINT NumViews,
    _In_reads_opt_(NumViews)  ID3D11ShaderResourceView* const* ppShaderResourceViews) {

    if (This == g_pImmediateContext && g_iDraw == 6 && NumViews >= 1 && ppShaderResourceViews && ppShaderResourceViews[0]) {
        g_iDraw = 6;
        auto pResource = CAfxShaderResourceViews::GetResource(ppShaderResourceViews[0]);
        if (pResource) {
            if (g_ReShadeAdvancedfx.IsConnected() && g_bEnableReShade) {
                ID3D11Resource* pDepthStencilResource = nullptr;
                if (g_pCurrentDepthStencilView) g_pCurrentDepthStencilView->GetResource(&pDepthStencilResource);
                g_bInOwnDraw = true;
                RenderProgressScope progress(RenderPhase::ReShade);
                g_ReShadeAdvancedfx.AdvancedfxRenderEffects(pResource, pDepthStencilResource);
                g_bInOwnDraw = false;
                if (pDepthStencilResource) pDepthStencilResource->Release();
            }
        }
    }

    return g_Old_PSSetShaderResources(This, StartSlot, NumViews, ppShaderResourceViews);
}*/

typedef void (STDMETHODCALLTYPE *PSSetShader_t)(ID3D11DeviceContext* This,
    /* [annotation] */
    _In_opt_  ID3D11PixelShader* pPixelShader,
    /* [annotation] */
    _In_reads_opt_(NumClassInstances)  ID3D11ClassInstance* const* ppClassInstances,
    UINT NumClassInstances);

PSSetShader_t g_Old_PSSetShader = nullptr;

typedef void (STDMETHODCALLTYPE *PSSetShaderResources_t)(ID3D11DeviceContext* This,
    _In_range_(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - 1) UINT StartSlot,
    _In_range_(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - StartSlot) UINT NumViews,
    _In_reads_opt_(NumViews) ID3D11ShaderResourceView* const* ppShaderResourceViews);

PSSetShaderResources_t g_Old_PSSetShaderResources = nullptr;

bool AfxReadPixelShaderName(ID3D11PixelShader* shader, char* out, UINT capacity, UINT& outSize) {
	outSize = 0;
	if (!out || capacity < 2) return false;
    out[0] = '\0';
    if (!shader) return false;
    UINT size = capacity - 1;
    if (FAILED(shader->GetPrivateData(WKPDID_D3DDebugObjectName, &size, out)) || size >= capacity)
        return false;
    out[size] = '\0';
    outSize = size;
	return true;
}

// WHAT CS2 DRAWS OVER THE FINISHED WORLD BEFORE PANORAMA: the crosshair (csgo_crosshair.vfx_ps) and
// the engine's debug overlays, ent_text and the like (ui.vfx_ps), straight onto the tonemapped back
// buffer after the tonemap and BEFORE the BeforeUi boundary (traced 2026-11-17). Composited at
// BeforeUi, the Environment took them for part of the world: snow was painted over the crosshair (and
// its light, a ring of taps round each pixel, spread its colour into specks) and over the overlay
// text, and wet ground mirrored them. The composite runs on that target just before the first of
// them instead. Which shaders they are is settled once per shader when it is bound (PSSetShader),
// so a draw only reads a flag.
//
// AND CS2'S OWN MENUS. With the pause menu (or the main menu over a map) up, Panorama draws it
// straight onto the back buffer after the tonemap (post_process.vfx_ps) and before the overlays,
// and the BeforeUi boundary does not come at all (traced 2026-11-17: post_process, then panorama /
// panorama_fancyquad for the whole menu, then ui.vfx_ps for the overlay text). Composited at the
// overlay text, the rain, the sky and the fog were drawn over the pause menu and the scoreboard.
// So the first Panorama draw onto the back buffer, after the world was tonemapped this present, is
// a boundary too.
enum class AfxBoundaryShader : unsigned char { None, Overlay, Panorama, Tonemap, SniperScope };
static std::unordered_map<ID3D11PixelShader*, AfxBoundaryShader> g_WorldOverlayShaders; // render thread only
static bool g_WorldOverlayShaderBound = false;
static bool g_WorldOverlayIsPanorama = false;   // the bound boundary shader is a Panorama one
static bool g_WorldTonemappedThisPresent = false; // post_process.vfx_ps was bound this present
static bool g_TonemapShaderBound = false;          // post_process.vfx_ps is the bound pixel shader
static bool g_SniperScopeShaderBound = false;      // legacy_sniper_scope.vfx_ps is the bound pixel shader
static ID3D11Resource* g_TonemapTarget = nullptr;  // what it drew into this present (compared, never used)
static AfxBoundaryShader AfxBoundaryShaderKind(ID3D11PixelShader* shader) {
    if (!shader) return AfxBoundaryShader::None;
    const auto known = g_WorldOverlayShaders.find(shader);
    if (known != g_WorldOverlayShaders.end()) return known->second;
    char name[64];
    UINT nameSize = 0;
    AfxBoundaryShader kind = AfxBoundaryShader::None;
    if (AfxReadPixelShaderName(shader, name, sizeof(name), nameSize)) {
        // The flashbang's white comes right after the tonemap (traced 2026-12-26). Composited over it, the
        // night relit the white as if it were the world: grey fog, with the gun left as a pale cutout.
        if (0 == strcmp(name, "csgo_crosshair.vfx_ps") || 0 == strcmp(name, "ui.vfx_ps")
            || 0 == strcmp(name, "csgo_flashbang_overlay.vfx_ps")) kind = AfxBoundaryShader::Overlay;
        else if (0 == strncmp(name, "panorama", 8)) kind = AfxBoundaryShader::Panorama;
        else if (0 == strcmp(name, "post_process.vfx_ps")) kind = AfxBoundaryShader::Tonemap;
        else if (0 == strcmp(name, "legacy_sniper_scope.vfx_ps")) kind = AfxBoundaryShader::SniperScope;
    }
    g_WorldOverlayShaders.emplace(shader, kind);
    return kind;
}
// Whether a render target view is the image the tonemap wrote this present: the finished world
// image Panorama then draws over. (Not the swap chain's buffer: CS2 presents from its own target.)
static bool AfxIsTonemapTarget(ID3D11RenderTargetView* target) {
    if (!target || !g_TonemapTarget) return false;
    ID3D11Resource* resource = nullptr;
    target->GetResource(&resource);
    if (!resource) return false;
    const bool same = resource == g_TonemapTarget;
    resource->Release();
    return same;
}
static void AfxCompositeEnvironmentBeforeOverlay(ID3D11DeviceContext* ctx);
// Every draw: notes the tonemap's target, then composites before an overlay or a menu if this is one.
static void AfxNoteBoundaryDraw(ID3D11DeviceContext* ctx) {
    // The wet film's off-screen reflections: CS2's probe constants and cube array, from a lit world draw.
    if (g_EnvironmentActive.load(std::memory_order_relaxed)) Filmmaker::Environment::ReflectionProbes_NoteDraw(ctx);
    if (g_TonemapShaderBound && ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        ID3D11RenderTargetView* target = nullptr;
        ctx->OMGetRenderTargets(1, &target, nullptr);
        if (target) {
            ID3D11Resource* resource = nullptr;
            target->GetResource(&resource);
            g_TonemapTarget = resource; // identity only: the reference is released at once
            if (resource) resource->Release();
            target->Release();
        }
    }
    if (g_WorldOverlayShaderBound)
        AfxCompositeEnvironmentBeforeOverlay(ctx);
}
static void AfxCompositeEnvironmentBeforeOverlay(ID3D11DeviceContext* ctx) {
    if (!g_WorldOverlayShaderBound || g_bInOwnDraw || g_BeforeUiFiredThisPresent || g_EnvironmentCompositedThisPresent
        || !g_EnvironmentFrame.active || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
        || !g_RenderCommands.CurrentThreadIsRenderThread())
        return;
    ID3D11RenderTargetView* target = nullptr;
    ctx->OMGetRenderTargets(1, &target, nullptr);
    if (!target) return;
    // A Panorama draw is a boundary only onto the image the tonemap wrote: Panorama also renders
    // panels into textures of its own.
    if (g_WorldOverlayIsPanorama && !AfxIsTonemapTarget(target)) { target->Release(); return; }
    // Only onto the display image (8-bit). The same shaders drawing into anything else is not this.
    D3D11_RENDER_TARGET_VIEW_DESC view = {};
    target->GetDesc(&view);
    const bool display = view.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS || view.Format == DXGI_FORMAT_R8G8B8A8_UNORM
        || view.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || view.Format == DXGI_FORMAT_B8G8R8A8_UNORM
        || view.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    if (display) {
        if (Filmmaker::MvmDebugLog_Active()) {
            static unsigned s_throttle = 0;
            if ((s_throttle++ % 300) == 0)
                Filmmaker::MvmDebugLog_LinefAlways("environment.overlay", "composite before the world overlays target=%p panorama=%d", (void*)target, int(g_WorldOverlayIsPanorama));
        }
        QpcScope environmentCost(g_hookCostAccum.environmentTotal);
        AfxRenderEnvironmentComposite(ctx, target);
    }
    target->Release();
}

static ID3D11Resource* g_pScopeCompositeSource = nullptr;
static ID3D11RenderTargetView* g_pScopeCompositeTarget = nullptr;
static unsigned g_ScopeCompositeIdleFrames = 0;

static void ResetScopeCompositeTarget() {
    g_ScopeCompositeIdleFrames = 0;
    if (g_pScopeCompositeTarget) {
        g_pScopeCompositeTarget->Release();
        g_pScopeCompositeTarget = nullptr;
    }
    if (g_pScopeCompositeSource) {
        g_pScopeCompositeSource->Release();
        g_pScopeCompositeSource = nullptr;
    }
}

// CS2's sniper scope pass: a Draw(4) with legacy_sniper_scope.vfx_ps, reading the tonemapped scene
// from t0 and writing the back buffer. Composites the Environment into that source before it runs.
static void AfxCompositeEnvironmentBeforeScope(ID3D11DeviceContext* ctx, UINT vertexCount) {
    if (!g_SniperScopeShaderBound || vertexCount != 4 || g_bInOwnDraw || g_BeforeUiFiredThisPresent || g_NativeScopeDrawnThisPresent
        || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || !g_RenderCommands.CurrentThreadIsRenderThread()
        || (!g_EnvironmentFrame.active && !g_LensRainActive.load(std::memory_order_relaxed)))
        return;
    g_NativeScopeDrawnThisPresent = true;
    g_ScopeCompositeIdleFrames = 0;
    if (!g_EnvironmentFrame.active || g_EnvironmentCompositedThisPresent) return;

    ID3D11ShaderResourceView* sourceView = nullptr;
    ctx->PSGetShaderResources(0, 1, &sourceView);
    if (!sourceView) return;
    D3D11_SHADER_RESOURCE_VIEW_DESC sourceDesc = {};
    sourceView->GetDesc(&sourceDesc);
    ID3D11Resource* source = nullptr;
    sourceView->GetResource(&source);
    sourceView->Release();
    if (!source) return;

    if (source != g_pScopeCompositeSource) {
        ResetScopeCompositeTarget();
        g_pScopeCompositeSource = source;
        g_pScopeCompositeSource->AddRef();
        if (sourceDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
            D3D11_RENDER_TARGET_VIEW_DESC targetDesc = {};
            targetDesc.Format = sourceDesc.Format;
            targetDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            targetDesc.Texture2D.MipSlice = sourceDesc.Texture2D.MostDetailedMip;
            ID3D11Device* device = nullptr;
            ctx->GetDevice(&device);
            if (device) {
                if (FAILED(device->CreateRenderTargetView(source, &targetDesc, &g_pScopeCompositeTarget))) g_pScopeCompositeTarget = nullptr;
                device->Release();
            }
        }
        Filmmaker::MvmDebugLog_LinefAlways("environment.scope",
            "scope pass source=%p format=%d dimension=%d target=%p",
            (void*)source, int(sourceDesc.Format), int(sourceDesc.ViewDimension), (void*)g_pScopeCompositeTarget);
    }
    source->Release();
    if (!g_pScopeCompositeTarget) return;
    QpcScope environmentCost(g_hookCostAccum.environmentTotal);
    AfxRenderEnvironmentComposite(ctx, g_pScopeCompositeTarget);
}

void STDMETHODCALLTYPE New_PSSetShader(ID3D11DeviceContext* This,
    /* [annotation] */
    _In_opt_  ID3D11PixelShader* pPixelShader,
    /* [annotation] */
    _In_reads_opt_(NumClassInstances)  ID3D11ClassInstance* const* ppClassInstances,
    UINT NumClassInstances) {

    if (
        !g_bInOwnDraw
        && This->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
        && g_RenderCommands.CurrentThreadIsRenderThread()
    ) {
        const bool envActive = g_EnvironmentActive.load(std::memory_order_relaxed);
        const bool rtActive = g_RtActive.load(std::memory_order_relaxed);
        const bool needBoundary = envActive || rtActive || g_LensRainActive.load(std::memory_order_relaxed);
        if (needBoundary) {
            const AfxBoundaryShader kind = AfxBoundaryShaderKind(pPixelShader);
            if (kind == AfxBoundaryShader::Tonemap) g_WorldTonemappedThisPresent = true;
            g_TonemapShaderBound = (envActive || rtActive) && kind == AfxBoundaryShader::Tonemap;
            g_WorldOverlayIsPanorama = kind == AfxBoundaryShader::Panorama;
            g_SniperScopeShaderBound = kind == AfxBoundaryShader::SniperScope;
            g_WorldOverlayShaderBound = envActive && !g_BeforeUiFiredThisPresent && !g_EnvironmentCompositedThisPresent
                && (kind == AfxBoundaryShader::Overlay || (kind == AfxBoundaryShader::Panorama && g_WorldTonemappedThisPresent));
        } else {
            g_TonemapShaderBound = false;
            g_WorldOverlayIsPanorama = false;
            g_SniperScopeShaderBound = false;
            g_WorldOverlayShaderBound = false;
        }
        if (rtActive) Filmmaker::RtLighting::RtLightingPipeline::Instance().OnPixelShaderBound(This, pPixelShader);

        const bool shadowProbeArmed = Filmmaker::ShadowMapProbe_Armed();
        const bool smokeWindowActive = g_bSmokeWindow && (g_bSmokeAbsorbanceWanted || Filmmaker::MvmDebugLog_Active());
        const bool needShaderName = 2 <= g_iRenderContextDebug
            || g_bDetectSmoke
            || smokeWindowActive
            || shadowProbeArmed;
        if (needShaderName) {
            char shaderName[1024];
            UINT shaderNameSize = 0;
            const bool hasShaderName = AfxReadPixelShaderName(pPixelShader, shaderName, sizeof(shaderName), shaderNameSize);
            const char* nameStr = hasShaderName ? shaderName : "";
            if (shadowProbeArmed)
                Filmmaker::ShadowMapProbe_NotePixelShader(pPixelShader, nameStr);
            if (smokeWindowActive) {
                SmokeWindowProbe(This, nameStr);
                if (g_bSmokeAbsorbanceWanted) g_SmokeAbsorbance.Note(This, nameStr);
            }
            if (2 <= g_iRenderContextDebug) {
                advancedfx::Message("AFXDEBUG: New_PSSetShader(0x%016x \"%s\" [%lu],0x%016x,%u)\n",
                    pPixelShader, nameStr, shaderNameSize,
                    ppClassInstances, NumClassInstances);
            }
            if (g_bDetectSmoke && pPixelShader && nullptr == ppClassInstances && NumClassInstances == 0) {
                if (hasShaderName && 0 == strcmp(shaderName, "write_smoke_depth_water_reflection.vfx_ps")) {
                    g_bDetectSmoke = false;
                    g_bDetectSmoke2 = true;
                }
            }
        }
    }

    // The engine re-setting the program it believes is bound leaves a held lit substitution in place.
    if (Filmmaker::PixelStateLayer::OnSetShader(This, pPixelShader, NumClassInstances)) return;
    g_Old_PSSetShader(This, pPixelShader, ppClassInstances, NumClassInstances);
}

void STDMETHODCALLTYPE New_PSSetShaderResources(ID3D11DeviceContext* This,
    _In_range_(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - 1) UINT StartSlot,
    _In_range_(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - StartSlot) UINT NumViews,
    _In_reads_opt_(NumViews) ID3D11ShaderResourceView* const* ppShaderResourceViews) {
    if (!g_bInOwnDraw
        && Filmmaker::ShadowMapProbe_Armed()
        && This->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE
        && g_RenderCommands.CurrentThreadIsRenderThread()) {
        Filmmaker::ShadowMapProbe_NoteShaderResources(
            This, StartSlot, NumViews, ppShaderResourceViews);
    }
    g_Old_PSSetShaderResources(This, StartSlot, NumViews, ppShaderResourceViews);
}

// Scene supersampling needs the viewport to follow the enlarged render target, or the engine
// would draw the normal-sized image into a corner of the bigger texture. Policy lives in
// Filmmaker/Render/RenderSupersample.h; this is only the interception site. Exact no-op unless
// a factor > 1 is active.
typedef void (STDMETHODCALLTYPE * DrawIndexed_t)( ID3D11DeviceContext * This,
    UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation);
typedef void (STDMETHODCALLTYPE * Draw_t)( ID3D11DeviceContext * This,
    UINT VertexCount, UINT StartVertexLocation);
typedef void (STDMETHODCALLTYPE * DrawInstanced_t)( ID3D11DeviceContext * This,
    UINT VertexCountPerInstance, UINT InstanceCount,
    UINT StartVertexLocation, UINT StartInstanceLocation);
typedef void (STDMETHODCALLTYPE * DrawIndexedInstanced_t)( ID3D11DeviceContext * This,
    UINT IndexCountPerInstance, UINT InstanceCount, UINT StartIndexLocation,
    INT BaseVertexLocation, UINT StartInstanceLocation);
// GPU-driven indirect draws. CS2's instanced-mesh scatter (grass tufts, ground litter)
// submits through THESE, not through the four direct Draw* entry points -- which is why
// every shader-name skip and scene-hook treatment missed it (measured 2026-08-20).
typedef void (STDMETHODCALLTYPE * DrawIndexedInstancedIndirect_t)( ID3D11DeviceContext * This,
    ID3D11Buffer* pBufferForArgs, UINT AlignedByteOffsetForArgs);
typedef void (STDMETHODCALLTYPE * DrawInstancedIndirect_t)( ID3D11DeviceContext * This,
    ID3D11Buffer* pBufferForArgs, UINT AlignedByteOffsetForArgs);
typedef HRESULT (STDMETHODCALLTYPE * Map_t)(ID3D11DeviceContext* This, ID3D11Resource* pResource,
    UINT Subresource, D3D11_MAP MapType, UINT MapFlags, D3D11_MAPPED_SUBRESOURCE* pMappedResource);
typedef void (STDMETHODCALLTYPE * Unmap_t)(ID3D11DeviceContext* This, ID3D11Resource* pResource,
    UINT Subresource);
typedef void (STDMETHODCALLTYPE * Dispatch_t)( ID3D11DeviceContext * This,
    UINT ThreadGroupCountX, UINT ThreadGroupCountY, UINT ThreadGroupCountZ);
typedef void (STDMETHODCALLTYPE * CopySubresourceRegion_t)( ID3D11DeviceContext * This,
    ID3D11Resource* pDstResource, UINT DstSubresource,
    UINT DstX, UINT DstY, UINT DstZ,
    ID3D11Resource* pSrcResource, UINT SrcSubresource,
    const D3D11_BOX* pSrcBox);
typedef void (STDMETHODCALLTYPE * CopyResource_t)( ID3D11DeviceContext * This,
    ID3D11Resource* pDstResource, ID3D11Resource* pSrcResource);
typedef void (STDMETHODCALLTYPE * UpdateSubresource_t)( ID3D11DeviceContext * This,
    ID3D11Resource* pDstResource, UINT DstSubresource, const D3D11_BOX* pDstBox,
    const void* pSrcData, UINT SrcRowPitch, UINT SrcDepthPitch);
typedef void (STDMETHODCALLTYPE * ResolveSubresource_t)( ID3D11DeviceContext * This,
    ID3D11Resource* pDstResource, UINT DstSubresource,
    ID3D11Resource* pSrcResource, UINT SrcSubresource, DXGI_FORMAT Format);

DrawIndexed_t g_Old_DrawIndexed = nullptr;
Draw_t g_Old_Draw = nullptr;
DrawInstanced_t g_Old_DrawInstanced = nullptr;
DrawIndexedInstanced_t g_Old_DrawIndexedInstanced = nullptr;
DrawIndexedInstancedIndirect_t g_Old_DrawIndexedInstancedIndirect = nullptr;
DrawInstancedIndirect_t g_Old_DrawInstancedIndirect = nullptr;
// Vendor multi-draw calls bypass ID3D11DeviceContext::Draw*. Resolve the ABI from the
// driver's already loaded module; no NVAPI SDK or redistributable is required.
using NvidiaMultiDraw_t = int (__cdecl*)(ID3D11DeviceContext*, UINT, ID3D11Buffer*, UINT, UINT);
NvidiaMultiDraw_t g_Old_NvidiaMultiDrawIndexed = nullptr;
NvidiaMultiDraw_t g_Old_NvidiaMultiDraw = nullptr;
thread_local bool g_inVendorMultiDraw = false;
Map_t g_Old_Map = nullptr;
Unmap_t g_Old_Unmap = nullptr;
Dispatch_t g_Old_Dispatch = nullptr;
CopySubresourceRegion_t g_Old_CopySubresourceRegion = nullptr;
CopyResource_t g_Old_CopyResource = nullptr;
UpdateSubresource_t g_Old_UpdateSubresource = nullptr;
ResolveSubresource_t g_Old_ResolveSubresource = nullptr;

bool AfxPlayersOnlyGreen_SkipSkyGpuDraw(ID3D11DeviceContext* context,
    unsigned drawArg0, unsigned drawArg1, const char* operation) {
    if(!g_bInOwnDraw&&!g_BeforeUiFiredThisPresent&&
        Filmmaker::Environment::SkipNativeSkyEffect(context,drawArg0,drawArg1))return true;
    if (g_bInOwnDraw || !Filmmaker::RenderPlayersOnlyGreen_Active()
        || !Filmmaker::SkyGpuProbe_IsPlayersOnlyGreenSkyDraw(context, drawArg0, drawArg1))
        return false;
    const unsigned ordinal = g_playersOnlyGreenSkyGpuSkips.fetch_add(1, std::memory_order_relaxed);
    if (ordinal < 64) {
        Filmmaker::MvmDebugLog_LinefAlways("render.playersonlygreen.skygpu",
            "skip=%u op=%s args=%u,%u target=scene reason=csgo_effects_cube_slot12",
            ordinal, operation ? operation : "?", drawArg0, drawArg1);
    }
    return true;
}

// ---- Players Only / Green Screen: foliage-pipeline draw skip ---------------------------------
// Detail-foliage sprites (grass tufts, branch/billboard cards) build their draw commands once
// and replay them outside the scene-object hooks: dropping their batch in the scene detour
// measurably does NOT remove them, and the per-element material write is ignored (only the
// colour modulate reaches them). Their one reliable identity is the pipeline itself -- the
// csgo_foliage shader family -- so while the green pass is armed their draws are dropped HERE,
// at the D3D boundary that every context (immediate and deferred command-list build) funnels
// through. Shaders are classified ONCE by debug name, then matched by pointer, so the steady
// state is a couple of pointer compares per draw.
constexpr unsigned kGreenFoliageVsCacheSize = 8;
constexpr unsigned kGreenOtherVsCacheSize = 192;
std::atomic<void*> g_greenFoliageVs[kGreenFoliageVsCacheSize] = {};
std::atomic<void*> g_greenOtherVs[kGreenOtherVsCacheSize] = {};
std::atomic<unsigned> g_greenFoliageGpuSkips{0};

static void ResetShaderPointerCaches() {
    g_WorldOverlayShaders.clear();
    g_WorldOverlayShaderBound = false;
    g_WorldOverlayIsPanorama = false;
    g_WorldTonemappedThisPresent = false;
    g_TonemapShaderBound = false;
    g_SniperScopeShaderBound = false;
    g_TonemapTarget = nullptr;
    for (unsigned i = 0; i < kGreenFoliageVsCacheSize; ++i)
        g_greenFoliageVs[i].store(nullptr, std::memory_order_relaxed);
    for (unsigned i = 0; i < kGreenOtherVsCacheSize; ++i)
        g_greenOtherVs[i].store(nullptr, std::memory_order_relaxed);
}

static bool GreenShaderNameContainsFoliage(ID3D11DeviceChild* shader) {
    if (!shader) return false;
    char name[256] = {};
    UINT size = sizeof(name) - 1;
    const bool named = SUCCEEDED(shader->GetPrivateData(WKPDID_D3DDebugObjectName, &size, name))
        && size < sizeof(name);
    if (named) name[size] = 0;
    // Vocabulary lives in the green module (builtins + the console-extendable skipshader list).
    const bool skip = named && Filmmaker::RenderPlayersOnlyGreen_ShaderNameIsSkipped(name);
    // Enumeration channel: every distinct vertex shader that draws while the pass is armed gets
    // ONE line here (this function only runs on cache misses). This is the evidence stream for
    // identifying leak pipelines whose names are not yet in the vocabulary -- read it at a view
    // that shows the leak, then experiment live with `render playersonlygreen skipshader add`.
    if (Filmmaker::MvmDebugLog_Active()) {
        static std::atomic<unsigned> s_enumLogged{0};
        if (s_enumLogged.fetch_add(1, std::memory_order_relaxed) < 192)
            Filmmaker::MvmDebugLog_LinefAlways("render.playersonlygreen.shaders",
                "vs=%p name='%s' skip=%d", (void*)shader,
                named ? name : "<unnamed>", skip ? 1 : 0);
    }
    return skip;
}

bool AfxPlayersOnlyGreen_SkipFoliageGpuDraw(ID3D11DeviceContext* context, const char* operation) {
    if (g_bInOwnDraw || !context) return false;
    if (!Filmmaker::RenderPlayersOnlyGreen_Active())
        return false;
    // The console can extend the skip vocabulary at runtime; a generation bump wipes the
    // pointer caches so every shader reclassifies against the new list.
    static std::atomic<unsigned> s_cacheGeneration{0};
    const unsigned generation = Filmmaker::RenderPlayersOnlyGreen_SkipShaderGeneration();
    if (s_cacheGeneration.exchange(generation, std::memory_order_acq_rel) != generation) {
        for (unsigned i = 0; i < kGreenFoliageVsCacheSize; ++i)
            g_greenFoliageVs[i].store(nullptr, std::memory_order_relaxed);
        for (unsigned i = 0; i < kGreenOtherVsCacheSize; ++i)
            g_greenOtherVs[i].store(nullptr, std::memory_order_relaxed);
    }
    ID3D11VertexShader* vs = nullptr;
    context->VSGetShader(&vs, nullptr, nullptr);
    if (!vs) return false;
    bool skip = false;
    bool known = false;
    for (unsigned i = 0; i < kGreenFoliageVsCacheSize && !known; ++i)
        if (g_greenFoliageVs[i].load(std::memory_order_relaxed) == vs) { skip = true; known = true; }
    for (unsigned i = 0; i < kGreenOtherVsCacheSize && !known; ++i)
        if (g_greenOtherVs[i].load(std::memory_order_relaxed) == vs) known = true;
    if (!known) {
        // First sighting: classify by debug name once, remember the pointer.
        skip = GreenShaderNameContainsFoliage(vs);
        std::atomic<void*>* cache = skip ? g_greenFoliageVs : g_greenOtherVs;
        const unsigned cacheSize = skip ? kGreenFoliageVsCacheSize : kGreenOtherVsCacheSize;
        for (unsigned i = 0; i < cacheSize; ++i) {
            void* expected = nullptr;
            if (cache[i].compare_exchange_strong(expected, (void*)vs, std::memory_order_relaxed)
                || expected == vs)
                break;
        }
    }
    vs->Release();
    if (!skip) return false;
    const unsigned ordinal = g_greenFoliageGpuSkips.fetch_add(1, std::memory_order_relaxed);
    if (ordinal < 32 && Filmmaker::MvmDebugLog_Active())
        Filmmaker::MvmDebugLog_LinefAlways("render.playersonlygreen.foliagegpu",
            "skip=%u op=%s reason=csgo_foliage_pipeline", ordinal, operation ? operation : "?");
    return true;
}

// The lens flare's sun: when this draw can be the sun disc sprite, the same draw again into the
// locator's target (LensSunLocator.h). Our own state changes must not reach the other hooks.
static void AfxRedrawForSun(ID3D11DeviceContext* ctx, const Filmmaker::LensSunDraw& d);
static void AfxLocateSun(ID3D11DeviceContext* ctx, const Filmmaker::LensSunDraw& d) {
    if (g_bInOwnDraw || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || !Filmmaker::LensSunLocator_Wanted()) return;
    g_SunLocatorTouchedThisFrame = true;
    g_bInOwnDraw = true;
    Filmmaker::LensSunLocator_AfterDraw(ctx, d, &AfxRedrawForSun);
    g_bInOwnDraw = false;
}

static bool SkyGpuRotationShouldRunThisDraw() {
    if (g_SkyRotationActive.load(std::memory_order_relaxed))
        return true;
    if (g_SkyRotationNeedsRelease.load(std::memory_order_relaxed)
        && g_SkyRotationNeedsRelease.exchange(false, std::memory_order_relaxed))
        return true;
    return false;
}

void STDMETHODCALLTYPE New_DrawIndexed( ID3D11DeviceContext * This,
    UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation) {
    if (g_inVendorMultiDraw || g_bInOwnDraw) { g_Old_DrawIndexed(This, IndexCount, StartIndexLocation, BaseVertexLocation); return; }
    AfxNoteBoundaryDraw(This);
    QpcScope drawCost(g_hookCostAccum.drawTotal); if (g_collectHookCost.load(std::memory_order_relaxed)) g_hookCostAccum.draws.fetch_add(1, std::memory_order_relaxed);
    const bool envActive = g_EnvironmentActive.load(std::memory_order_relaxed);
    if (envActive) Filmmaker::Environment::ObserveFoliageInputs(This);
    if (!g_BeforeUiFiredThisPresent && (envActive || g_RtActive.load(std::memory_order_relaxed) || Filmmaker::RenderSceneCapture_WantsProjection())) {
        Filmmaker::Environment::ObserveViewmodel(This);
        if (g_RtActive.load(std::memory_order_relaxed)) AfxRtObserveViewmodelMatrix(This);
    }
    if (Filmmaker::ShadowMapProbe_Armed())
        Filmmaker::ShadowMapProbe_NoteDraw(This, "DrawIndexed", IndexCount,
            StartIndexLocation, (UINT)BaseVertexLocation, 0, _ReturnAddress());
    // Small indexed calls include full-screen quads; large geometry/UI batches are irrelevant
    // to the exact 1600x1200 composite boundary and would fill the bounded trace immediately.
    if (IndexCount <= 12)
        AfxProbeGpuWork(This, _ReturnAddress(), "DrawIndexed",
            IndexCount, StartIndexLocation, (UINT)BaseVertexLocation, 0);
    Filmmaker::SkyGpuProbe_NoteDraw(This, "DrawIndexed", IndexCount, StartIndexLocation,
        (UINT)BaseVertexLocation, 0, _ReturnAddress());
    if (AfxPlayersOnlyGreen_SkipSkyGpuDraw(This, IndexCount, 1, "DrawIndexed"))
        return;
    if (AfxPlayersOnlyGreen_SkipFoliageGpuDraw(This, "DrawIndexed"))
        return;
    const bool rtActive = g_RtActive.load(std::memory_order_relaxed);
    if (rtActive && g_TonemapShaderBound && !g_RtTonemapInterceptedThisPresent && !g_BeforeUiFiredThisPresent
        && This->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && g_RenderCommands.CurrentThreadIsRenderThread()
        && AfxRtTryTonemapIntercept(This))
        return;
    std::optional<Filmmaker::RtLighting::RtLightingPipeline::DrawScope> rtDrawScope;
    if (rtActive && !g_BeforeUiFiredThisPresent && !g_TonemapShaderBound) {
        rtDrawScope.emplace(&Filmmaker::RtLighting::RtLightingPipeline::Instance(), This, nullptr);
        if (rtDrawScope->ShouldSkipDraw()) return;
    }
    OptionalNativeMaterialScopes environmentMaterial(This, !g_BeforeUiFiredThisPresent && !rtActive);
    Filmmaker::SmokeAppearance::Scope smokeAppearance(This, true);
    Filmmaker::WorldWarp::DrawScope worldWarpDraw(This, !g_BeforeUiFiredThisPresent);
    if (worldWarpDraw.ShouldSkip()) return;
    const bool runSkyRot = SkyGpuRotationShouldRunThisDraw();
    Filmmaker::SkyGpuRotationScope skyRotation = runSkyRot ? Filmmaker::SkyGpuRotation_BeginDraw(This) : Filmmaker::SkyGpuRotationScope{};
    { QpcScope nativeCost(g_hookCostAccum.drawNative); g_Old_DrawIndexed(This, IndexCount, StartIndexLocation, BaseVertexLocation); }
    AfxLocateSun(This, { Filmmaker::LensSunDraw::DrawIndexed, IndexCount, 1, StartIndexLocation, BaseVertexLocation, 0 });
    // Right after CS2's post-process: its raw input against its finished output, for the tone
    // curve that puts probe light into the frame's colours (EnvironmentReflectionProbes.h).
    if (g_TonemapShaderBound && envActive) Filmmaker::Environment::ReflectionProbes_AfterTonemap(This);
    if (!g_BeforeUiFiredThisPresent && environmentMaterial.Active() && TimedBeginNativeMaterialDraw(This)) { QpcScope extraCost(g_hookCostAccum.drawExtra);
        g_Old_DrawIndexed(This, IndexCount, StartIndexLocation, BaseVertexLocation);
        if (Filmmaker::Environment::BeginNativeMaterialBaseline(This)) { g_Old_DrawIndexed(This, IndexCount, StartIndexLocation, BaseVertexLocation); }
        if (Filmmaker::Environment::BeginNativeMaterialWithoutFixtures(This)) { g_Old_DrawIndexed(This, IndexCount, StartIndexLocation, BaseVertexLocation); }
        if (Filmmaker::Environment::BeginNativeMaterialCoverage(This)) { g_Old_DrawIndexed(This, IndexCount, StartIndexLocation, BaseVertexLocation); }
        Filmmaker::Environment::EndNativeMaterialDraw(This);
    }
    worldWarpDraw.End(); // the capture below must see the unbent skeleton
    const bool rtVm = rtDrawScope && rtDrawScope->CapturingViewmodel() && !g_RtSyncARanThisPresent;
    const Filmmaker::Environment::ViewmodelDrawRange vmRange{StartIndexLocation, BaseVertexLocation, 0, true};
    if ((envActive || rtVm) && !g_BeforeUiFiredThisPresent &&
        TimedBeginAnimatedCasterDraw(This, IndexCount, 1, rtVm ? &vmRange : nullptr)) { GPU_PASS_SCOPE(This, "casters: stream-out capture");
        g_Old_DrawIndexed(This, IndexCount, StartIndexLocation, BaseVertexLocation);
        Filmmaker::Environment::EndAnimatedCasterDraw(This);
    }
    if (runSkyRot) Filmmaker::SkyGpuRotation_EndDraw(This, skyRotation);
}

void STDMETHODCALLTYPE New_Draw( ID3D11DeviceContext * This,
    UINT VertexCount, UINT StartVertexLocation) {
    if (g_inVendorMultiDraw || g_bInOwnDraw) { g_Old_Draw(This, VertexCount, StartVertexLocation); return; }
    AfxNoteBoundaryDraw(This);
    QpcScope drawCost(g_hookCostAccum.drawTotal); if (g_collectHookCost.load(std::memory_order_relaxed)) g_hookCostAccum.draws.fetch_add(1, std::memory_order_relaxed);
    const bool envActive = g_EnvironmentActive.load(std::memory_order_relaxed);
    if (envActive) Filmmaker::Environment::ObserveFoliageInputs(This);
    if (!g_BeforeUiFiredThisPresent && (envActive || g_RtActive.load(std::memory_order_relaxed) || Filmmaker::RenderSceneCapture_WantsProjection())) {
        Filmmaker::Environment::ObserveViewmodel(This);
        if (g_RtActive.load(std::memory_order_relaxed)) AfxRtObserveViewmodelMatrix(This);
    }
    if (Filmmaker::ShadowMapProbe_Armed())
        Filmmaker::ShadowMapProbe_NoteDraw(This, "Draw", VertexCount,
            StartVertexLocation, 0, 0, _ReturnAddress());
    AfxProbeGpuWork(This, _ReturnAddress(), "Draw",
        VertexCount, StartVertexLocation, 0, 0);
    Filmmaker::SkyGpuProbe_NoteDraw(This, "Draw", VertexCount, StartVertexLocation, 0, 0,
        _ReturnAddress());
    if (AfxPlayersOnlyGreen_SkipFoliageGpuDraw(This, "Draw"))
        return;
    AfxCompositeEnvironmentBeforeScope(This, VertexCount);
    const bool rtActive = g_RtActive.load(std::memory_order_relaxed);
    if (rtActive && g_TonemapShaderBound && !g_RtTonemapInterceptedThisPresent && !g_BeforeUiFiredThisPresent
        && This->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && g_RenderCommands.CurrentThreadIsRenderThread()
        && AfxRtTryTonemapIntercept(This))
        return;
    std::optional<Filmmaker::RtLighting::RtLightingPipeline::DrawScope> rtDrawScope;
    if (rtActive && !g_BeforeUiFiredThisPresent && !g_TonemapShaderBound) {
        rtDrawScope.emplace(&Filmmaker::RtLighting::RtLightingPipeline::Instance(), This, nullptr);
        if (rtDrawScope->ShouldSkipDraw()) return;
    }
    OptionalNativeMaterialScopes environmentMaterial(This, !g_BeforeUiFiredThisPresent && !rtActive);
    Filmmaker::SmokeAppearance::Scope smokeAppearance(This, true);
    Filmmaker::WorldWarp::DrawScope worldWarpDraw(This, !g_BeforeUiFiredThisPresent);
    if (worldWarpDraw.ShouldSkip()) return;
    const bool runSkyRot = SkyGpuRotationShouldRunThisDraw();
    Filmmaker::SkyGpuRotationScope skyRotation = runSkyRot ? Filmmaker::SkyGpuRotation_BeginDraw(This) : Filmmaker::SkyGpuRotationScope{};
    { QpcScope nativeCost(g_hookCostAccum.drawNative); g_Old_Draw(This, VertexCount, StartVertexLocation); }
    AfxLocateSun(This, { Filmmaker::LensSunDraw::Draw, VertexCount, 1, StartVertexLocation, 0, 0 });
    // Right after CS2's post-process: its raw input against its finished output, for the tone
    // curve that puts probe light into the frame's colours (EnvironmentReflectionProbes.h).
    if (g_TonemapShaderBound && envActive) Filmmaker::Environment::ReflectionProbes_AfterTonemap(This);
    if (!g_BeforeUiFiredThisPresent && environmentMaterial.Active() && TimedBeginNativeMaterialDraw(This)) { QpcScope extraCost(g_hookCostAccum.drawExtra);
        g_Old_Draw(This, VertexCount, StartVertexLocation);
        if (Filmmaker::Environment::BeginNativeMaterialBaseline(This)) { g_Old_Draw(This, VertexCount, StartVertexLocation); }
        if (Filmmaker::Environment::BeginNativeMaterialWithoutFixtures(This)) { g_Old_Draw(This, VertexCount, StartVertexLocation); }
        if (Filmmaker::Environment::BeginNativeMaterialCoverage(This)) { g_Old_Draw(This, VertexCount, StartVertexLocation); }
        Filmmaker::Environment::EndNativeMaterialDraw(This);
    }
    worldWarpDraw.End();
    const bool rtVm = rtDrawScope && rtDrawScope->CapturingViewmodel() && !g_RtSyncARanThisPresent;
    const Filmmaker::Environment::ViewmodelDrawRange vmRange{StartVertexLocation, 0, 0, false};
    if ((envActive || rtVm) && !g_BeforeUiFiredThisPresent &&
        TimedBeginAnimatedCasterDraw(This, VertexCount, 1, rtVm ? &vmRange : nullptr)) { GPU_PASS_SCOPE(This, "casters: stream-out capture");
        g_Old_Draw(This, VertexCount, StartVertexLocation);
        Filmmaker::Environment::EndAnimatedCasterDraw(This);
    }
    if (runSkyRot) Filmmaker::SkyGpuRotation_EndDraw(This, skyRotation);
}

static void AfxRedrawForSun(ID3D11DeviceContext* ctx, const Filmmaker::LensSunDraw& d) {
    switch (d.kind) {
    case Filmmaker::LensSunDraw::Draw: g_Old_Draw(ctx, d.count, d.start); break;
    case Filmmaker::LensSunDraw::DrawIndexed: g_Old_DrawIndexed(ctx, d.count, d.start, d.baseVertex); break;
    case Filmmaker::LensSunDraw::DrawInstanced: g_Old_DrawInstanced(ctx, d.count, d.instances, d.start, d.startInstance); break;
    case Filmmaker::LensSunDraw::DrawIndexedInstanced: g_Old_DrawIndexedInstanced(ctx, d.count, d.instances, d.start, d.baseVertex, d.startInstance); break;
    }
}

void STDMETHODCALLTYPE New_DrawIndexedInstanced(ID3D11DeviceContext * This,
    UINT IndexCountPerInstance, UINT InstanceCount, UINT StartIndexLocation,
    INT BaseVertexLocation, UINT StartInstanceLocation) {
    if (g_inVendorMultiDraw || g_bInOwnDraw) { g_Old_DrawIndexedInstanced(This, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation); return; }
    AfxNoteBoundaryDraw(This);
    QpcScope drawCost(g_hookCostAccum.drawTotal); if (g_collectHookCost.load(std::memory_order_relaxed)) g_hookCostAccum.draws.fetch_add(1, std::memory_order_relaxed);
    const bool envActive = g_EnvironmentActive.load(std::memory_order_relaxed);
    if (envActive) Filmmaker::Environment::ObserveFoliageInputs(This);
    if (!g_BeforeUiFiredThisPresent && (envActive || g_RtActive.load(std::memory_order_relaxed) || Filmmaker::RenderSceneCapture_WantsProjection())) {
        Filmmaker::Environment::ObserveViewmodel(This);
        if (g_RtActive.load(std::memory_order_relaxed)) AfxRtObserveViewmodelMatrix(This);
    }
    if (Filmmaker::ShadowMapProbe_Armed())
        Filmmaker::ShadowMapProbe_NoteDraw(This, "DrawIndexedInstanced", IndexCountPerInstance,
            InstanceCount, StartIndexLocation, (UINT)BaseVertexLocation, _ReturnAddress());
    Filmmaker::SkyGpuProbe_NoteDraw(This, "DrawIndexedInstanced", IndexCountPerInstance,
        InstanceCount, StartIndexLocation, (UINT)BaseVertexLocation, _ReturnAddress());
    if (AfxPlayersOnlyGreen_SkipSkyGpuDraw(This, IndexCountPerInstance, InstanceCount,
        "DrawIndexedInstanced"))
        return;
    if (AfxPlayersOnlyGreen_SkipFoliageGpuDraw(This, "DrawIndexedInstanced"))
        return;
    const bool rtActive = g_RtActive.load(std::memory_order_relaxed);
    if (rtActive && g_TonemapShaderBound && !g_RtTonemapInterceptedThisPresent && !g_BeforeUiFiredThisPresent
        && This->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && g_RenderCommands.CurrentThreadIsRenderThread()
        && AfxRtTryTonemapIntercept(This))
        return;
    std::optional<Filmmaker::RtLighting::RtLightingPipeline::DrawScope> rtDrawScope;
    if (rtActive && !g_BeforeUiFiredThisPresent && !g_TonemapShaderBound) {
        rtDrawScope.emplace(&Filmmaker::RtLighting::RtLightingPipeline::Instance(), This, nullptr);
        if (rtDrawScope->ShouldSkipDraw()) return;
    }
    OptionalNativeMaterialScopes environmentMaterial(This, !g_BeforeUiFiredThisPresent && !rtActive);
    Filmmaker::SmokeAppearance::Scope smokeAppearance(This, true);
    Filmmaker::WorldWarp::DrawScope worldWarpDraw(This, !g_BeforeUiFiredThisPresent);
    if (worldWarpDraw.ShouldSkip()) return;
    const bool runSkyRot = SkyGpuRotationShouldRunThisDraw();
    Filmmaker::SkyGpuRotationScope skyRotation = runSkyRot ? Filmmaker::SkyGpuRotation_BeginDraw(This) : Filmmaker::SkyGpuRotationScope{};
    { QpcScope nativeCost(g_hookCostAccum.drawNative); g_Old_DrawIndexedInstanced(This, IndexCountPerInstance, InstanceCount, StartIndexLocation,
        BaseVertexLocation, StartInstanceLocation); }
    AfxLocateSun(This, { Filmmaker::LensSunDraw::DrawIndexedInstanced, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation });
    if (g_TonemapShaderBound && envActive) Filmmaker::Environment::ReflectionProbes_AfterTonemap(This);
    if (!g_BeforeUiFiredThisPresent && environmentMaterial.Active() && TimedBeginNativeMaterialDraw(This)) { QpcScope extraCost(g_hookCostAccum.drawExtra);
        g_Old_DrawIndexedInstanced(This, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
        if (Filmmaker::Environment::BeginNativeMaterialBaseline(This)) { g_Old_DrawIndexedInstanced(This, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation); }
        if (Filmmaker::Environment::BeginNativeMaterialWithoutFixtures(This)) { g_Old_DrawIndexedInstanced(This, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation); }
        if (Filmmaker::Environment::BeginNativeMaterialCoverage(This)) { g_Old_DrawIndexedInstanced(This, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation); }
        Filmmaker::Environment::EndNativeMaterialDraw(This);
    }
    worldWarpDraw.End();
    const bool rtVm = rtDrawScope && rtDrawScope->CapturingViewmodel() && !g_RtSyncARanThisPresent;
    const Filmmaker::Environment::ViewmodelDrawRange vmRange{StartIndexLocation, BaseVertexLocation, StartInstanceLocation, true};
    if ((envActive || rtVm) && !g_BeforeUiFiredThisPresent &&
        TimedBeginAnimatedCasterDraw(This, IndexCountPerInstance, InstanceCount, rtVm ? &vmRange : nullptr)) { GPU_PASS_SCOPE(This, "casters: stream-out capture");
        g_Old_DrawIndexedInstanced(This, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
        Filmmaker::Environment::EndAnimatedCasterDraw(This);
    }
    if (runSkyRot) Filmmaker::SkyGpuRotation_EndDraw(This, skyRotation);
}

void STDMETHODCALLTYPE New_DrawInstanced( ID3D11DeviceContext * This,
    UINT VertexCountPerInstance, UINT InstanceCount,
    UINT StartVertexLocation, UINT StartInstanceLocation) {
    if (g_inVendorMultiDraw || g_bInOwnDraw) { g_Old_DrawInstanced(This, VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation); return; }
    AfxNoteBoundaryDraw(This);
    QpcScope drawCost(g_hookCostAccum.drawTotal); if (g_collectHookCost.load(std::memory_order_relaxed)) g_hookCostAccum.draws.fetch_add(1, std::memory_order_relaxed);
    const bool envActive = g_EnvironmentActive.load(std::memory_order_relaxed);
    if (envActive) Filmmaker::Environment::ObserveFoliageInputs(This);
    if (!g_BeforeUiFiredThisPresent && (envActive || g_RtActive.load(std::memory_order_relaxed) || Filmmaker::RenderSceneCapture_WantsProjection())) {
        Filmmaker::Environment::ObserveViewmodel(This);
        if (g_RtActive.load(std::memory_order_relaxed)) AfxRtObserveViewmodelMatrix(This);
    }
    if (Filmmaker::ShadowMapProbe_Armed())
        Filmmaker::ShadowMapProbe_NoteDraw(This, "DrawInstanced", VertexCountPerInstance,
            InstanceCount, StartVertexLocation, StartInstanceLocation, _ReturnAddress());
    AfxProbeGpuWork(This, _ReturnAddress(), "DrawInstanced",
        VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation);
    Filmmaker::SkyGpuProbe_NoteDraw(This, "DrawInstanced", VertexCountPerInstance, InstanceCount,
        StartVertexLocation, StartInstanceLocation, _ReturnAddress());
    if (AfxPlayersOnlyGreen_SkipFoliageGpuDraw(This, "DrawInstanced"))
        return;
    const bool rtActive = g_RtActive.load(std::memory_order_relaxed);
    if (rtActive && g_TonemapShaderBound && !g_RtTonemapInterceptedThisPresent && !g_BeforeUiFiredThisPresent
        && This->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && g_RenderCommands.CurrentThreadIsRenderThread()
        && AfxRtTryTonemapIntercept(This))
        return;
    std::optional<Filmmaker::RtLighting::RtLightingPipeline::DrawScope> rtDrawScope;
    if (rtActive && !g_BeforeUiFiredThisPresent && !g_TonemapShaderBound) {
        rtDrawScope.emplace(&Filmmaker::RtLighting::RtLightingPipeline::Instance(), This, nullptr);
        if (rtDrawScope->ShouldSkipDraw()) return;
    }
    OptionalNativeMaterialScopes environmentMaterial(This, !g_BeforeUiFiredThisPresent && !rtActive);
    Filmmaker::SmokeAppearance::Scope smokeAppearance(This, true);
    Filmmaker::WorldWarp::DrawScope worldWarpDraw(This, !g_BeforeUiFiredThisPresent);
    if (worldWarpDraw.ShouldSkip()) return;
    const bool runSkyRot = SkyGpuRotationShouldRunThisDraw();
    Filmmaker::SkyGpuRotationScope skyRotation = runSkyRot ? Filmmaker::SkyGpuRotation_BeginDraw(This) : Filmmaker::SkyGpuRotationScope{};
    { QpcScope nativeCost(g_hookCostAccum.drawNative); g_Old_DrawInstanced(This, VertexCountPerInstance, InstanceCount,
        StartVertexLocation, StartInstanceLocation); }
    AfxLocateSun(This, { Filmmaker::LensSunDraw::DrawInstanced, VertexCountPerInstance, InstanceCount, StartVertexLocation, 0, StartInstanceLocation });
    if (g_TonemapShaderBound && envActive) Filmmaker::Environment::ReflectionProbes_AfterTonemap(This);
    if (!g_BeforeUiFiredThisPresent && environmentMaterial.Active() && TimedBeginNativeMaterialDraw(This)) { QpcScope extraCost(g_hookCostAccum.drawExtra);
        g_Old_DrawInstanced(This, VertexCountPerInstance, InstanceCount,
        StartVertexLocation, StartInstanceLocation);
        if (Filmmaker::Environment::BeginNativeMaterialBaseline(This)) { g_Old_DrawInstanced(This, VertexCountPerInstance, InstanceCount,
        StartVertexLocation, StartInstanceLocation); }
        if (Filmmaker::Environment::BeginNativeMaterialWithoutFixtures(This)) { g_Old_DrawInstanced(This, VertexCountPerInstance, InstanceCount,
        StartVertexLocation, StartInstanceLocation); }
        if (Filmmaker::Environment::BeginNativeMaterialCoverage(This)) { g_Old_DrawInstanced(This, VertexCountPerInstance, InstanceCount,
        StartVertexLocation, StartInstanceLocation); }
        Filmmaker::Environment::EndNativeMaterialDraw(This);
    }
    worldWarpDraw.End();
    const bool rtVm = rtDrawScope && rtDrawScope->CapturingViewmodel() && !g_RtSyncARanThisPresent;
    const Filmmaker::Environment::ViewmodelDrawRange vmRange{StartVertexLocation, 0, StartInstanceLocation, false};
    if ((envActive || rtVm) && !g_BeforeUiFiredThisPresent &&
        TimedBeginAnimatedCasterDraw(This, VertexCountPerInstance, InstanceCount, rtVm ? &vmRange : nullptr)) { GPU_PASS_SCOPE(This, "casters: stream-out capture");
        g_Old_DrawInstanced(This, VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation);
        Filmmaker::Environment::EndAnimatedCasterDraw(This);
    }
    if (runSkyRot) Filmmaker::SkyGpuRotation_EndDraw(This, skyRotation);
}

// Indirect draws carry no CPU-side counts: the GPU supplies them from an args buffer. There is
// nothing to classify per element, so the policy is deliberately coarse -- while the green pass
// is armed, GPU-driven scatter is dropped wholesale. That is exactly what a chroma plate wants
// (the ground under the scatter is already painted green), and it is the ONLY mechanism that
// reaches these draws. Controllable/verifiable with `render playersonlygreen indirect 0|1`.
bool AfxPlayersOnlyGreen_SkipIndirectDraw(ID3D11DeviceContext* context, const char* operation) {
    if (g_bInOwnDraw || !context) return false;
    if (!Filmmaker::RenderPlayersOnlyGreen_Active())
        return false;
    if (!Filmmaker::RenderPlayersOnlyGreen_IndirectSkipEnabled()) return false;
    static std::atomic<unsigned> s_logged{0};
    const unsigned ordinal = s_logged.fetch_add(1, std::memory_order_relaxed);
    if (ordinal < 24 && Filmmaker::MvmDebugLog_Active()) {
        ID3D11VertexShader* vs = nullptr;
        context->VSGetShader(&vs, nullptr, nullptr);
        char name[256] = {};
        UINT size = sizeof(name) - 1;
        const bool named = vs
            && SUCCEEDED(vs->GetPrivateData(WKPDID_D3DDebugObjectName, &size, name))
            && size < sizeof(name);
        if (named) name[size] = 0;
        if (vs) vs->Release();
        Filmmaker::MvmDebugLog_LinefAlways("render.playersonlygreen.indirect",
            "skip=%u op=%s vs='%s'", ordinal, operation ? operation : "?",
            named && name[0] ? name : "<unnamed>");
    }
    return true;
}

int NvidiaMultiDraw(NvidiaMultiDraw_t original, ID3D11DeviceContext* context,
    UINT count, ID3D11Buffer* arguments, UINT offset, UINT stride, bool indexed, const char* operation) {
    if (g_inVendorMultiDraw || g_bInOwnDraw)
        return original(context, count, arguments, offset, stride);
    QpcScope drawCost(g_hookCostAccum.drawTotal);
    if (g_collectHookCost.load(std::memory_order_relaxed)) g_hookCostAccum.draws.fetch_add(count, std::memory_order_relaxed);
    const bool envActive = g_EnvironmentActive.load(std::memory_order_relaxed);
    if (envActive) Filmmaker::Environment::ObserveFoliageInputs(context);
    if (!g_BeforeUiFiredThisPresent && (envActive || g_RtActive.load(std::memory_order_relaxed) || Filmmaker::RenderSceneCapture_WantsProjection())) {
        Filmmaker::Environment::ObserveViewmodel(context);
        if (g_RtActive.load(std::memory_order_relaxed)) AfxRtObserveViewmodelMatrix(context);
    }
    if (AfxPlayersOnlyGreen_SkipIndirectDraw(context, operation)) return 0;
    const bool rtActive = g_RtActive.load(std::memory_order_relaxed);
    std::optional<Filmmaker::RtLighting::RtLightingPipeline::DrawScope> rtDrawScope;
    if (rtActive && !g_BeforeUiFiredThisPresent && !g_TonemapShaderBound) {
        rtDrawScope.emplace(&Filmmaker::RtLighting::RtLightingPipeline::Instance(), context, nullptr);
        if (rtDrawScope->ShouldSkipDraw()) return 0;
    }
    OptionalNativeMaterialScopes environmentMaterial(context, !g_BeforeUiFiredThisPresent && !rtActive);
    Filmmaker::SmokeAppearance::Scope smokeAppearance(context);
    Filmmaker::WorldWarp::DrawScope worldWarpDraw(context, !g_BeforeUiFiredThisPresent);
    if (worldWarpDraw.ShouldSkip()) return 0;
    // Keep native multi-draw submission intact. Verified skinned depth draws also
    // replay through SO; the capture reads only their bounded argument records.
    // Driver fallback Draw* calls remain inside this outer scope.
    struct VendorScope {
        VendorScope() { g_inVendorMultiDraw = true; }
        ~VendorScope() { g_inVendorMultiDraw = false; }
    } vendorScope;
    if (Filmmaker::MvmDebugLog_Active()) {
        static std::atomic<unsigned> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
            Filmmaker::MvmDebugLog_LinefAlways("relight.multidraw",
                "op=%s context=%u count=%u offset=%u stride=%u beforeUi=%u",
                operation, UINT(context->GetType()), count, offset, stride, UINT(g_BeforeUiFiredThisPresent));
    }
    int result;
    { QpcScope nativeCost(g_hookCostAccum.drawNative); result=original(context, count, arguments, offset, stride); }
    worldWarpDraw.End();
    if (envActive && !g_BeforeUiFiredThisPresent && Filmmaker::Environment::BeginAnimatedCasterIndirectDraw(context,arguments, offset, stride, count, indexed)) { GPU_PASS_SCOPE(context, "casters: stream-out capture");
        original(context, count, arguments, offset, stride);
        Filmmaker::Environment::EndAnimatedCasterDraw(context);
    }
    return result;
}

int __cdecl New_NvidiaMultiDrawIndexed(ID3D11DeviceContext* context,
    UINT count, ID3D11Buffer* arguments, UINT offset, UINT stride) {
    return NvidiaMultiDraw(g_Old_NvidiaMultiDrawIndexed, context, count, arguments, offset, stride, true,
        "NvAPI_D3D11_MultiDrawIndexedInstancedIndirect");
}

int __cdecl New_NvidiaMultiDraw(ID3D11DeviceContext* context,
    UINT count, ID3D11Buffer* arguments, UINT offset, UINT stride) {
    return NvidiaMultiDraw(g_Old_NvidiaMultiDraw, context, count, arguments, offset, stride, false,
        "NvAPI_D3D11_MultiDrawInstancedIndirect");
}

// Asked every present until both hooks are in: the driver can load nvapi64.dll after the first
// present, and giving up then left every NVIDIA multi-draw outside our lighting for the session.
void EnsureVendorMultiDrawHooks() {
    if (g_Old_NvidiaMultiDrawIndexed && g_Old_NvidiaMultiDraw) return;
    const HMODULE driver = GetModuleHandleW(L"nvapi64.dll");
    if (!driver) return;
    using QueryInterface_t = void* (__cdecl*)(UINT);
    const auto query = reinterpret_cast<QueryInterface_t>(GetProcAddress(driver, "nvapi_QueryInterface"));
    if (!query) return;
    // Published interface IDs and signatures: NVIDIA/nvapi nvapi_interface.h and nvapi.h.
    auto indexed = g_Old_NvidiaMultiDrawIndexed ? nullptr : reinterpret_cast<NvidiaMultiDraw_t>(query(0x59e890f9));
    auto plain = g_Old_NvidiaMultiDraw ? nullptr : reinterpret_cast<NvidiaMultiDraw_t>(query(0xd4e26bbf));
    if (!indexed && !plain) return;
    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    if (indexed) {
        g_Old_NvidiaMultiDrawIndexed = indexed;
        DetourAttach(&(PVOID&)g_Old_NvidiaMultiDrawIndexed, New_NvidiaMultiDrawIndexed);
    }
    if (plain) {
        g_Old_NvidiaMultiDraw = plain;
        DetourAttach(&(PVOID&)g_Old_NvidiaMultiDraw, New_NvidiaMultiDraw);
    }
    const LONG result = DetourTransactionCommit();
    Filmmaker::MvmDebugLog_LinefAlways("relight.multidraw.hook",
        "indexed=%p plain=%p result=%ld", indexed, plain, result);
    if (result != NO_ERROR) {
        if (indexed) g_Old_NvidiaMultiDrawIndexed = nullptr;
        if (plain) g_Old_NvidiaMultiDraw = nullptr;
    }
}

void STDMETHODCALLTYPE New_DrawIndexedInstancedIndirect( ID3D11DeviceContext * This,
    ID3D11Buffer* pBufferForArgs, UINT AlignedByteOffsetForArgs) {
    if (g_inVendorMultiDraw || g_bInOwnDraw) { g_Old_DrawIndexedInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); return; }
    QpcScope drawCost(g_hookCostAccum.drawTotal); if (g_collectHookCost.load(std::memory_order_relaxed)) g_hookCostAccum.draws.fetch_add(1, std::memory_order_relaxed);
    const bool envActive = g_EnvironmentActive.load(std::memory_order_relaxed);
    if (envActive) Filmmaker::Environment::ObserveFoliageInputs(This);
    if (!g_BeforeUiFiredThisPresent && (envActive || g_RtActive.load(std::memory_order_relaxed) || Filmmaker::RenderSceneCapture_WantsProjection())) {
        Filmmaker::Environment::ObserveViewmodel(This);
        if (g_RtActive.load(std::memory_order_relaxed)) AfxRtObserveViewmodelMatrix(This);
    }
    if (AfxPlayersOnlyGreen_SkipIndirectDraw(This, "DrawIndexedInstancedIndirect"))
        return;
    const bool rtActive = g_RtActive.load(std::memory_order_relaxed);
    std::optional<Filmmaker::RtLighting::RtLightingPipeline::DrawScope> rtDrawScope;
    if (rtActive && !g_BeforeUiFiredThisPresent && !g_TonemapShaderBound) {
        rtDrawScope.emplace(&Filmmaker::RtLighting::RtLightingPipeline::Instance(), This, nullptr);
        if (rtDrawScope->ShouldSkipDraw()) return;
    }
    OptionalNativeMaterialScopes environmentMaterial(This, !g_BeforeUiFiredThisPresent && !rtActive);
    Filmmaker::SmokeAppearance::Scope smokeAppearance(This, true);
    Filmmaker::WorldWarp::DrawScope worldWarpDraw(This, !g_BeforeUiFiredThisPresent);
    if (worldWarpDraw.ShouldSkip()) return;
    { QpcScope nativeCost(g_hookCostAccum.drawNative); g_Old_DrawIndexedInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); }
    if (!g_BeforeUiFiredThisPresent && environmentMaterial.Active() && TimedBeginNativeMaterialDraw(This)) { QpcScope extraCost(g_hookCostAccum.drawExtra);
        g_Old_DrawIndexedInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs);
        if (Filmmaker::Environment::BeginNativeMaterialBaseline(This)) { g_Old_DrawIndexedInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); }
        if (Filmmaker::Environment::BeginNativeMaterialWithoutFixtures(This)) { g_Old_DrawIndexedInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); }
        if (Filmmaker::Environment::BeginNativeMaterialCoverage(This)) { g_Old_DrawIndexedInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); }
        Filmmaker::Environment::EndNativeMaterialDraw(This);
    }
    worldWarpDraw.End();
    if (envActive && !g_BeforeUiFiredThisPresent && Filmmaker::Environment::BeginAnimatedCasterIndirectDraw(This, pBufferForArgs, AlignedByteOffsetForArgs, 20, 1, true)) { GPU_PASS_SCOPE(This, "casters: stream-out capture");
        g_Old_DrawIndexedInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs);
        Filmmaker::Environment::EndAnimatedCasterDraw(This);
    }
}

void STDMETHODCALLTYPE New_DrawInstancedIndirect( ID3D11DeviceContext * This,
    ID3D11Buffer* pBufferForArgs, UINT AlignedByteOffsetForArgs) {
    if (g_inVendorMultiDraw || g_bInOwnDraw) { g_Old_DrawInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); return; }
    QpcScope drawCost(g_hookCostAccum.drawTotal); if (g_collectHookCost.load(std::memory_order_relaxed)) g_hookCostAccum.draws.fetch_add(1, std::memory_order_relaxed);
    const bool envActive = g_EnvironmentActive.load(std::memory_order_relaxed);
    if (envActive) Filmmaker::Environment::ObserveFoliageInputs(This);
    if (!g_BeforeUiFiredThisPresent && (envActive || g_RtActive.load(std::memory_order_relaxed) || Filmmaker::RenderSceneCapture_WantsProjection())) {
        Filmmaker::Environment::ObserveViewmodel(This);
        if (g_RtActive.load(std::memory_order_relaxed)) AfxRtObserveViewmodelMatrix(This);
    }
    if (AfxPlayersOnlyGreen_SkipIndirectDraw(This, "DrawInstancedIndirect"))
        return;
    const bool rtActive = g_RtActive.load(std::memory_order_relaxed);
    std::optional<Filmmaker::RtLighting::RtLightingPipeline::DrawScope> rtDrawScope;
    if (rtActive && !g_BeforeUiFiredThisPresent && !g_TonemapShaderBound) {
        rtDrawScope.emplace(&Filmmaker::RtLighting::RtLightingPipeline::Instance(), This, nullptr);
        if (rtDrawScope->ShouldSkipDraw()) return;
    }
    OptionalNativeMaterialScopes environmentMaterial(This, !g_BeforeUiFiredThisPresent && !rtActive);
    Filmmaker::SmokeAppearance::Scope smokeAppearance(This, true);
    Filmmaker::WorldWarp::DrawScope worldWarpDraw(This, !g_BeforeUiFiredThisPresent);
    if (worldWarpDraw.ShouldSkip()) return;
    { QpcScope nativeCost(g_hookCostAccum.drawNative); g_Old_DrawInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); }
    if (!g_BeforeUiFiredThisPresent && environmentMaterial.Active() && TimedBeginNativeMaterialDraw(This)) { QpcScope extraCost(g_hookCostAccum.drawExtra);
        g_Old_DrawInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs);
        if (Filmmaker::Environment::BeginNativeMaterialBaseline(This)) { g_Old_DrawInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); }
        if (Filmmaker::Environment::BeginNativeMaterialWithoutFixtures(This)) { g_Old_DrawInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); }
        if (Filmmaker::Environment::BeginNativeMaterialCoverage(This)) { g_Old_DrawInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs); }
        Filmmaker::Environment::EndNativeMaterialDraw(This);
    }
    worldWarpDraw.End();
    if (envActive && !g_BeforeUiFiredThisPresent && Filmmaker::Environment::BeginAnimatedCasterIndirectDraw(This, pBufferForArgs, AlignedByteOffsetForArgs, 16, 1, false)) { GPU_PASS_SCOPE(This, "casters: stream-out capture");
        g_Old_DrawInstancedIndirect(This, pBufferForArgs, AlignedByteOffsetForArgs);
        Filmmaker::Environment::EndAnimatedCasterDraw(This);
    }
}

namespace {
// Tracks in-flight Map resources forwarded to gated observers on this thread so toggling a
// feature off mid-Map still dispatches the matching NoteUnmap without leaking map entries.
struct ThreadMappedResources {
    static constexpr size_t kInlineCap = 8;
    ID3D11Resource* inlineRes[kInlineCap]{};
    size_t inlineCount = 0;
    std::vector<ID3D11Resource*> overflow;

    bool Empty() const { return inlineCount == 0 && overflow.empty(); }

    void Track(ID3D11Resource* res) {
        if (!res) return;
        for (size_t i = 0; i < inlineCount; ++i)
            if (inlineRes[i] == res) return;
        for (ID3D11Resource* existing : overflow)
            if (existing == res) return;
        if (inlineCount < kInlineCap) inlineRes[inlineCount++] = res;
        else overflow.push_back(res);
    }

    bool Untrack(ID3D11Resource* res) {
        if (!res) return false;
        for (size_t i = 0; i < inlineCount; ++i) {
            if (inlineRes[i] == res) {
                inlineRes[i] = inlineRes[--inlineCount];
                return true;
            }
        }
        for (size_t i = 0; i < overflow.size(); ++i) {
            if (overflow[i] == res) {
                overflow[i] = overflow.back();
                overflow.pop_back();
                return true;
            }
        }
        return false;
    }
};
thread_local ThreadMappedResources t_smokeMapped;
thread_local ThreadMappedResources t_skyRotMapped;
thread_local ThreadMappedResources t_shadowProbeMapped;
thread_local ThreadMappedResources t_foliageMapped;

inline bool FoliageTransferTrackingNeeded() {
    return g_EnvironmentActive.load(std::memory_order_relaxed)
        || g_EnvironmentGraceFrames.load(std::memory_order_relaxed) > 0;
}
} // namespace

HRESULT STDMETHODCALLTYPE New_Map(ID3D11DeviceContext* This, ID3D11Resource* pResource,
	UINT Subresource, D3D11_MAP MapType, UINT MapFlags, D3D11_MAPPED_SUBRESOURCE* pMappedResource) {
	const HRESULT result = g_Old_Map(This, pResource, Subresource, MapType, MapFlags, pMappedResource);
	if (g_bInOwnDraw || FAILED(result) || !pMappedResource)
		return result;
	Filmmaker::SkyGpuProbe_NoteMap(pResource, pMappedResource->pData);
	if (Filmmaker::ShadowMapProbe_Armed()) {
		t_shadowProbeMapped.Track(pResource);
		Filmmaker::ShadowMapProbe_NoteMap(pResource, pMappedResource->pData);
	}
	if (g_SkyRotationActive.load(std::memory_order_relaxed)) {
		t_skyRotMapped.Track(pResource);
		Filmmaker::SkyGpuRotation_NoteMap(pResource, pMappedResource->pData);
	}
	if (g_SmokeTrackingActive.load(std::memory_order_relaxed)
		&& (MapType == D3D11_MAP_WRITE_DISCARD || MapType == D3D11_MAP_WRITE || MapType == D3D11_MAP_WRITE_NO_OVERWRITE)) {
		t_smokeMapped.Track(pResource);
		Filmmaker::SmokeAppearance::NoteMap(pResource, MapType, pMappedResource->pData);
	}
	if (FoliageTransferTrackingNeeded() && MapType != D3D11_MAP_READ) {
		t_foliageMapped.Track(pResource);
		Filmmaker::Environment::NoteFoliageConstantMap(pResource, MapType, pMappedResource->pData);
	}
	if (g_RtActive.load(std::memory_order_relaxed) && MapType != D3D11_MAP_READ)
		Filmmaker::RtLighting::RtLightingPipeline::Instance().NoteBufferMutation(pResource);
	return result;
}

void STDMETHODCALLTYPE New_Unmap(ID3D11DeviceContext* This, ID3D11Resource* pResource, UINT Subresource) {
	if (!g_bInOwnDraw) {
		Filmmaker::SkyGpuProbe_NoteUnmap(pResource);
		if ((!t_shadowProbeMapped.Empty() && t_shadowProbeMapped.Untrack(pResource))
			|| Filmmaker::ShadowMapProbe_Armed()) {
			Filmmaker::ShadowMapProbe_NoteUnmap(pResource);
		}
		if ((!t_skyRotMapped.Empty() && t_skyRotMapped.Untrack(pResource))
			|| g_SkyRotationActive.load(std::memory_order_relaxed)) {
			Filmmaker::SkyGpuRotation_NoteUnmap(pResource);
		}
		if ((!t_smokeMapped.Empty() && t_smokeMapped.Untrack(pResource))
			|| g_SmokeTrackingActive.load(std::memory_order_relaxed))
			Filmmaker::SmokeAppearance::NoteUnmap(pResource);
		if ((!t_foliageMapped.Empty() && t_foliageMapped.Untrack(pResource))
			|| FoliageTransferTrackingNeeded()) {
			Filmmaker::Environment::NoteFoliageConstantUnmap(pResource);
		}
	}
	g_Old_Unmap(This, pResource, Subresource);
}

typedef void (STDMETHODCALLTYPE* DispatchIndirect_t)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
DispatchIndirect_t g_Old_DispatchIndirect=nullptr;
void STDMETHODCALLTYPE New_DispatchIndirect(ID3D11DeviceContext* This, ID3D11Buffer* buffer, UINT offset) {
    if (g_bInOwnDraw) { g_Old_DispatchIndirect(This, buffer, offset); return; }
    Filmmaker::SmokeAppearance::Scope smokeAppearance(This, true, true);
    g_Old_DispatchIndirect(This, buffer, offset);
}
void STDMETHODCALLTYPE New_Dispatch( ID3D11DeviceContext * This,
    UINT ThreadGroupCountX, UINT ThreadGroupCountY, UINT ThreadGroupCountZ) {
    if (g_bInOwnDraw) { g_Old_Dispatch(This, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ); return; }
    AfxProbeGpuWork(This, _ReturnAddress(), "Dispatch",
        ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ, 0);
    Filmmaker::SmokeAppearance::Scope smokeAppearance(This, true, true);
    g_Old_Dispatch(This, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
}

void STDMETHODCALLTYPE New_CopySubresourceRegion( ID3D11DeviceContext * This,
    ID3D11Resource* pDstResource, UINT DstSubresource,
    UINT DstX, UINT DstY, UINT DstZ,
    ID3D11Resource* pSrcResource, UINT SrcSubresource,
    const D3D11_BOX* pSrcBox) {
    if (!g_bInOwnDraw) {
        AfxProbeTextureTransfer(_ReturnAddress(), "CopySubresourceRegion",
            pDstResource, pSrcResource, DstX, DstY, pSrcBox);
        if (g_SmokeTrackingActive.load(std::memory_order_relaxed))
            Filmmaker::SmokeAppearance::NoteCopy(pDstResource, pSrcResource, DstX, pSrcBox);
        if (FoliageTransferTrackingNeeded())
            Filmmaker::Environment::InvalidateFoliageConstantCopy(pDstResource);
        if (g_RtActive.load(std::memory_order_relaxed))
            Filmmaker::RtLighting::RtLightingPipeline::Instance().NoteBufferMutation(pDstResource);
    }
    g_Old_CopySubresourceRegion(This, pDstResource, DstSubresource,
        DstX, DstY, DstZ, pSrcResource, SrcSubresource, pSrcBox);
}

void STDMETHODCALLTYPE New_CopyResource( ID3D11DeviceContext * This,
    ID3D11Resource* pDstResource, ID3D11Resource* pSrcResource) {
    if (!g_bInOwnDraw) {
        AfxProbeTextureTransfer(_ReturnAddress(), "CopyResource",
            pDstResource, pSrcResource, 0, 0, nullptr);
        if (g_SmokeTrackingActive.load(std::memory_order_relaxed))
            Filmmaker::SmokeAppearance::NoteCopy(pDstResource, pSrcResource);
        if (FoliageTransferTrackingNeeded())
            Filmmaker::Environment::InvalidateFoliageConstantCopy(pDstResource);
        if (g_RtActive.load(std::memory_order_relaxed))
            Filmmaker::RtLighting::RtLightingPipeline::Instance().NoteBufferMutation(pDstResource);
    }
    g_Old_CopyResource(This, pDstResource, pSrcResource);
}

void STDMETHODCALLTYPE New_UpdateSubresource(ID3D11DeviceContext* This,
    ID3D11Resource* pDstResource, UINT DstSubresource, const D3D11_BOX* pDstBox,
    const void* pSrcData, UINT SrcRowPitch, UINT SrcDepthPitch) {
    if (!g_bInOwnDraw) {
        Filmmaker::SkyGpuProbe_NoteUpdateSubresource(pDstResource, pSrcData, SrcRowPitch, SrcDepthPitch);
        if (g_SmokeTrackingActive.load(std::memory_order_relaxed))
            Filmmaker::SmokeAppearance::NoteUpdate(pDstResource, pDstBox, pSrcData);
        if (FoliageTransferTrackingNeeded())
            Filmmaker::Environment::NoteFoliageConstantUpdate(pDstResource, pDstBox, pSrcData);
        if (g_RtActive.load(std::memory_order_relaxed))
            Filmmaker::RtLighting::RtLightingPipeline::Instance().NoteBufferMutation(pDstResource);
        if (Filmmaker::ShadowMapProbe_Armed())
            Filmmaker::ShadowMapProbe_NoteUpdateSubresource(
                pDstResource, pSrcData, SrcRowPitch, SrcDepthPitch);
    }
    g_Old_UpdateSubresource(This, pDstResource, DstSubresource, pDstBox,
        pSrcData, SrcRowPitch, SrcDepthPitch);
}

void STDMETHODCALLTYPE New_ResolveSubresource( ID3D11DeviceContext * This,
    ID3D11Resource* pDstResource, UINT DstSubresource,
    ID3D11Resource* pSrcResource, UINT SrcSubresource, DXGI_FORMAT Format) {
    if (!g_bInOwnDraw) {
        AfxProbeTextureTransfer(_ReturnAddress(), "ResolveSubresource",
            pDstResource, pSrcResource, 0, 0, nullptr);
    }
    g_Old_ResolveSubresource(This, pDstResource, DstSubresource,
        pSrcResource, SrcSubresource, Format);
}

typedef void (STDMETHODCALLTYPE * RSSetViewports_t)( ID3D11DeviceContext * This,
    UINT NumViewports,
    const D3D11_VIEWPORT *pViewports);

RSSetViewports_t g_Old_RSSetViewports = nullptr;

void STDMETHODCALLTYPE New_RSSetViewports( ID3D11DeviceContext * This,
    UINT NumViewports,
    const D3D11_VIEWPORT *pViewports) {
    Filmmaker::PixelStateLayer::OnSetViewports(This, NumViewports, pViewports);

    if(!g_bInOwnDraw && pViewports && NumViewports && (g_iDraw == 1 || g_iDraw == 2) &&
       This->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE &&
       Filmmaker::IsWorldDepthBand(pViewports[0].MinDepth, pViewports[0].MaxDepth)) {
        g_worldBandMax = pViewports[0].MaxDepth;
        g_RtWorldBandMax = pViewports[0].MaxDepth;
    }

    // Read-only evidence for the viewmodel's depth/projection boundary. Never infer
    // "hands" from pixel distance: a nearby wall can occupy exactly the same depth.
    if(!g_bInOwnDraw && pViewports && NumViewports &&
       This->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE && Filmmaker::MvmDebugLog_Active()) {
        static ULONGLONG probeUntil=0, nextProbe=0;
        auto now=GetTickCount64();
        if(now>=nextProbe){probeUntil=now+20;nextProbe=now+3000;}
        if(now<probeUntil){
            const auto &vp=pViewports[0];
            Filmmaker::MvmDebugLog_Linef("environment.view-depth",
                "stage=%d beforeUi=%d vp=(%.1f %.1f %.1f %.1f) depth=(%.9f %.9f)",
                g_iDraw,int(g_BeforeUiFiredThisPresent),vp.TopLeftX,vp.TopLeftY,vp.Width,vp.Height,vp.MinDepth,vp.MaxDepth);
        }
    }

    if(pViewports && NumViewports && NumViewports <= 16 && Filmmaker::RenderSupersample_ViewportAdjustmentActive()) {
        D3D11_VIEWPORT scaled[16];
        memcpy(scaled, pViewports, sizeof(D3D11_VIEWPORT) * NumViewports);
        bool any = false;
        for(UINT i = 0; i < NumViewports; ++i) {
            if(Filmmaker::RenderSupersample_AdjustViewport(scaled[i])) any = true;
        }
        if(any) {
            AfxProbeViewportSet(This, _ReturnAddress(), NumViewports, pViewports, scaled);
            g_Old_RSSetViewports(This, NumViewports, scaled);
            return;
        }
        AfxProbeViewportSet(This, _ReturnAddress(), NumViewports, pViewports, scaled);
    }

    g_Old_RSSetViewports(This, NumViewports, pViewports);
}

// The scissor is a hard clip applied AFTER the viewport transform, so an unscaled scissor
// confines the enlarged render to the original rectangle (measured: the scene appeared in the
// top-left quadrant of the frame). Must be scaled together with the viewport.
typedef void (STDMETHODCALLTYPE * RSSetScissorRects_t)( ID3D11DeviceContext * This,
    UINT NumRects,
    const D3D11_RECT *pRects);

RSSetScissorRects_t g_Old_RSSetScissorRects = nullptr;

void STDMETHODCALLTYPE New_RSSetScissorRects( ID3D11DeviceContext * This,
    UINT NumRects,
    const D3D11_RECT *pRects) {

    D3D11_TEXTURE2D_DESC boundTarget = {};
    const bool scaledSceneTarget =
        Filmmaker::RenderSupersample_ViewportAdjustmentActive()
        && AfxGetBoundRenderTargetDesc(This, boundTarget)
        && AfxIsScaledSceneTarget(boundTarget);
    if(pRects && NumRects && NumRects <= 16 && scaledSceneTarget) {
        AfxProbeScissorOwnerStack(NumRects, pRects);
        D3D11_RECT scaled[16];
        memcpy(scaled, pRects, sizeof(D3D11_RECT) * NumRects);
        bool any = false;
        for(UINT i = 0; i < NumRects; ++i) {
            if(Filmmaker::RenderSupersample_AdjustScissor(scaled[i])) any = true;
        }
        if(any) {
            AfxProbeScissorSet(This, _ReturnAddress(), NumRects, pRects, scaled);
            g_Old_RSSetScissorRects(This, NumRects, scaled);
            return;
        }
        AfxProbeScissorSet(This, _ReturnAddress(), NumRects, pRects, scaled);
    }

    g_Old_RSSetScissorRects(This, NumRects, pRects);
}

void Hook_Context(ID3D11DeviceContext * pDeviceContext) {
    EnsureVendorMultiDrawHooks();
    void **vtable = *(void***)pDeviceContext;

    // (We can not use vtable detours here, becuse something writes them back after we did that.)
    // PSSetShaderResources is intentionally not detoured yet: the startup path must remain
    // stable while the shadow-resource probe is being brought up. OM targets, pixel shaders,
    // and constant updates are sufficient to identify the native shadow pass first.

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    g_Old_PSSetShaderResources = (PSSetShaderResources_t)vtable[8];
    g_Old_DrawIndexed = (DrawIndexed_t)vtable[12];
    g_Old_Draw = (Draw_t)vtable[13];
    g_Old_DrawIndexedInstanced = (DrawIndexedInstanced_t)vtable[20];
    g_Old_DrawInstanced = (DrawInstanced_t)vtable[21];
    g_Old_DrawIndexedInstancedIndirect = (DrawIndexedInstancedIndirect_t)vtable[39];
    g_Old_DrawInstancedIndirect = (DrawInstancedIndirect_t)vtable[40];
    g_Old_Map = (Map_t)vtable[14];
    g_Old_Unmap = (Unmap_t)vtable[15];
    g_Old_Dispatch = (Dispatch_t)vtable[41];
    g_Old_DispatchIndirect = (DispatchIndirect_t)vtable[42];
    g_Old_CopySubresourceRegion = (CopySubresourceRegion_t)vtable[46];
    g_Old_CopyResource = (CopyResource_t)vtable[47];
    g_Old_UpdateSubresource = (UpdateSubresource_t)vtable[48];
    g_Old_ResolveSubresource = (ResolveSubresource_t)vtable[57];
    g_Old_PSSetShader = (PSSetShader_t)vtable[9];
    g_Old_OMSetRenderTargets = (OMSetRenderTargets_t)vtable[33];
    g_Old_OMSetBlendState = (OMSetBlendState_t)vtable[35];
    g_Old_OMSetDepthStencilState = (OMSetDepthStencilState_t)vtable[36];
    g_Old_ClearDepthStencilView = (ClearDepthStencilView_t)vtable[53];
    g_Old_ClearRenderTargetView = (ClearRenderTargetView_t)vtable[50];
    g_Old_RSSetViewports = (RSSetViewports_t)vtable[44];    // ID3D11DeviceContext::RSSetViewports
    g_Old_RSSetScissorRects = (RSSetScissorRects_t)vtable[45]; // ...::RSSetScissorRects
    //g_Old_ResolveSubresource = (ResolveSubresource_t)vtable[57];
    // See the note above; enable this only after the probe has a stable startup/runtime test.
    DetourAttach(&(PVOID&)g_Old_DrawIndexed, New_DrawIndexed);
    DetourAttach(&(PVOID&)g_Old_Draw, New_Draw);
    DetourAttach(&(PVOID&)g_Old_DrawIndexedInstanced, New_DrawIndexedInstanced);
    DetourAttach(&(PVOID&)g_Old_DrawInstanced, New_DrawInstanced);
    DetourAttach(&(PVOID&)g_Old_DrawIndexedInstancedIndirect, New_DrawIndexedInstancedIndirect);
    DetourAttach(&(PVOID&)g_Old_DrawInstancedIndirect, New_DrawInstancedIndirect);
    DetourAttach(&(PVOID&)g_Old_Map, New_Map);
    DetourAttach(&(PVOID&)g_Old_Unmap, New_Unmap);
    DetourAttach(&(PVOID&)g_Old_Dispatch, New_Dispatch);
    DetourAttach(&(PVOID&)g_Old_DispatchIndirect, New_DispatchIndirect);
    DetourAttach(&(PVOID&)g_Old_CopySubresourceRegion, New_CopySubresourceRegion);
    DetourAttach(&(PVOID&)g_Old_CopyResource, New_CopyResource);
    DetourAttach(&(PVOID&)g_Old_UpdateSubresource, New_UpdateSubresource);
    DetourAttach(&(PVOID&)g_Old_ResolveSubresource, New_ResolveSubresource);
    DetourAttach(&(PVOID&)g_Old_PSSetShader, New_PSSetShader);
    DetourAttach(&(PVOID&)g_Old_OMSetRenderTargets, New_OMSetRenderTargets);
    DetourAttach(&(PVOID&)g_Old_OMSetBlendState, New_OMSetBlendState);
    DetourAttach(&(PVOID&)g_Old_OMSetDepthStencilState, New_OMSetDepthStencilState);
    DetourAttach(&(PVOID&)g_Old_ClearDepthStencilView, New_ClearDepthStencilView);
    DetourAttach(&(PVOID&)g_Old_ClearRenderTargetView, New_ClearRenderTargetView);
    DetourAttach(&(PVOID&)g_Old_RSSetViewports, New_RSSetViewports);
    DetourAttach(&(PVOID&)g_Old_RSSetScissorRects, New_RSSetScissorRects);
    //DetourAttach(&(PVOID&)g_Old_ResolveSubresource, New_ResolveSubresource);
    Filmmaker::PixelStateLayer::Attach(pDeviceContext);
    if(NO_ERROR != DetourTransactionCommit()) {
        ErrorBox("Failed attaching on ID1D11RenderContext.");
    } else Filmmaker::PixelStateLayer::Commit(g_Old_PSSetShader);
}

typedef HRESULT(WINAPI* D3D11CreateDevice_t)(IDXGIAdapter*,D3D_DRIVER_TYPE,HMODULE,UINT,const D3D_FEATURE_LEVEL*,UINT,UINT,ID3D11Device**,D3D_FEATURE_LEVEL*,ID3D11DeviceContext**);
D3D11CreateDevice_t g_Old_D3D11CreateDevice = nullptr;

HRESULT WINAPI New_D3D11CreateDevice(
    IDXGIAdapter *pAdapter,
    D3D_DRIVER_TYPE DriverType,
    HMODULE Software,
    UINT Flags,
    const D3D_FEATURE_LEVEL *pFeatureLevels,
    UINT FeatureLevels,
    UINT SDKVersion,
    ID3D11Device **ppDevice,
    D3D_FEATURE_LEVEL *pFeatureLevel,
    ID3D11DeviceContext **ppImmediateContext
    ) {

    // Only CS2's own render system gets the engine treatment below. NVIDIA's overlays (Ansel's
    // NvCamera64, NvPresent64, nvapi) and Direct2D create devices in this process too, and Ansel's
    // can come first. Forcing our flag onto Ansel's device crashed CS2 at startup (issue #114), and
    // "first device wins" then hooked Ansel's device instead of the engine's.
    char caller[MAX_PATH] = "?";
    HMODULE callerModule = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCSTR)_ReturnAddress(), &callerModule) && callerModule)
        GetModuleFileNameA(callerModule, caller, MAX_PATH);
    const char* callerName = caller;
    for (const char* p = caller; *p; ++p)
        if (*p == '\\' || *p == '/') callerName = p + 1;
    const bool engineCaller = 0 == _stricmp(callerName, "rendersystemdx11.dll");

    // The serial-driver flag (D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS) is now
    // opt-in: -mvmSerialDriver on the launch line, NVIDIA only. It was forced on every NVIDIA engine
    // device against a crash in the driver's parallel shader compiler, but that crash came from our
    // own relit shaders and was fixed there (Docs/effects/whole-map-relighting.md, "Driver compiles
    // of the owned variants"); CS2 crashed the same way with the flag set. Meanwhile the flag on the
    // engine's device is what the reporter of issue #114 isolated as the startup crash beside NVIDIA
    // Ansel on a GTX 1660 Ti. The switch stays for diagnosing a driver compile crash.
    const bool wantSerialDriver = nullptr != wcsstr(GetCommandLineW(), L"-mvmSerialDriver");
    UINT lightingAdapterVendor = 0;
    DXGI_ADAPTER_DESC lightingAdapterDesc{};
    if (engineCaller && pAdapter && SUCCEEDED(pAdapter->GetDesc(&lightingAdapterDesc))) {
        lightingAdapterVendor = lightingAdapterDesc.VendorId;
    } else if (engineCaller && !pAdapter && DriverType == D3D_DRIVER_TYPE_HARDWARE) {
        IDXGIFactory1* lightingFactory = nullptr;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&lightingFactory)))) {
            IDXGIAdapter1* lightingAdapter = nullptr;
            if (SUCCEEDED(lightingFactory->EnumAdapters1(0, &lightingAdapter))) {
                if (SUCCEEDED(lightingAdapter->GetDesc(&lightingAdapterDesc))) lightingAdapterVendor = lightingAdapterDesc.VendorId;
                lightingAdapter->Release();
            }
            lightingFactory->Release();
        }
    }
    if (wantSerialDriver && lightingAdapterVendor == 0x10de) Flags |= D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
    Filmmaker::MvmDebugLog_LinefAlways("relight.device", "caller=%s vendor=%04x creationFlags=%08x serialDriver=%u",
        callerName, lightingAdapterVendor, Flags, UINT((Flags & D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS) != 0));

#ifdef _DEBUG
    //Flags = Flags | D3D11_CREATE_DEVICE_DEBUG;
#endif
    HRESULT result = g_Old_D3D11CreateDevice(
        pAdapter, DriverType, Software, Flags, pFeatureLevels, FeatureLevels, SDKVersion, ppDevice, pFeatureLevel, ppImmediateContext);

    // Only the engine's first device is detoured. Detours patch the implementation's code, so
    // later devices of the same implementation are covered already. Re-detouring for a later one (the
    // shell's folder picker, an overlay, a video decoder) frees trampolines the render thread may be
    // executing, and can move the hooks between a wrapper (ReShade's proxy) and the native device.
    // Every ExecuteCommandList relies on the hooked device and the hooked context being the same
    // layer: a proxy command list executed on the native context faults inside d3d11.dll.
    static std::atomic<bool> s_engineDeviceHooked(false);
    const bool hookDevice = engineCaller && SUCCEEDED(result) && ppDevice && *ppDevice && !s_engineDeviceHooked.exchange(true);
    {
        char line[256];
        snprintf(line, sizeof(line), "caller=%s thread=%lu flags=%08x hr=%08x device=%p hooked=%d",
            callerName, GetCurrentThreadId(), Flags, (unsigned)result, ppDevice ? (void*)*ppDevice : nullptr, hookDevice ? 1 : 0);
        Filmmaker::BugReport_Record("dx11.createdevice", line);
        Filmmaker::MvmDebugLog_LinefAlways("dx11.createdevice", "%s", line);
    }

    if(hookDevice) {
        void **vtable = *(void***)*ppDevice;
        // (We can not use vtable detours here, becuse something writes them back after we New_CreateRenderTargetViewdid that.)
        DetourTransactionBegin();
        DetourUpdateThread(GetCurrentThread());
        //g_Old_CreateShaderResourceView = (CreateShaderResourceView_t)vtable[7];
        g_Old_CreateRenderTargetView = (CreateRenderTargetView_t)vtable[9];
        g_Old_CreateVertexShader = (CreateVertexShader_t)vtable[12];
        g_Old_CreatePixelShader = (CreatePixelShader_t)vtable[15];
        g_Old_CreateComputeShader = (CreateComputeShader_t)vtable[18];
        //DetourAttach(&(PVOID&)g_Old_CreateShaderResourceView, New_CreateShaderResourceView);
        DetourAttach(&(PVOID&)g_Old_CreateRenderTargetView, New_CreateRenderTargetView);
        // Thread-safe shader metadata only; no diagnostic bytecode cache or worker file I/O.
        DetourAttach(&(PVOID&)g_Old_CreateVertexShader, New_CreateVertexShader);
        DetourAttach(&(PVOID&)g_Old_CreatePixelShader, New_CreatePixelShader);
        DetourAttach(&(PVOID&)g_Old_CreateComputeShader, New_CreateComputeShader);
        if(NO_ERROR != DetourTransactionCommit()) {
            ErrorBox("Failed attaching in D3D11CreateDevice.");
        }

        ID3D11DeviceContext * pContext = nullptr;
        (*ppDevice)->GetImmediateContext(&pContext);
        if(pContext) {
            Hook_Context(pContext);
            pContext->Release();
        }
    }

    return result;
}

void Before_Present() {
    RenderProgressScope progress(RenderPhase::BeforePresent);
    EnsureVendorMultiDrawHooks();
    RefreshHotPathFeatureFlags();
    if (Filmmaker::OwnedInterfaceDetail::UnderRenderDoc())
        Filmmaker::FlushDeferredOwnedInterfaces();
    HookCost_EndFrame();
    {   // Frame boundary of the GPU pass profile (zero-cost no-op while it is off).
        static bool s_gpuProfileWasOn = false;
        const bool gpuProfileOn = Filmmaker::GpuProfile::Enabled();
        if (gpuProfileOn || s_gpuProfileWasOn) {
            s_gpuProfileWasOn = gpuProfileOn;
            ID3D11DeviceContext* immediate = nullptr;
            if (g_pDevice) g_pDevice->GetImmediateContext(&immediate);
            if (immediate) { Filmmaker::GpuProfile::OnPresent(immediate); immediate->Release(); }
        }
    }
    QpcScope presentCost(g_hookCostAccum.presentTotal);
    g_bInOwnDraw = true;

    // Re-arm the scaled-preview once-per-present latch for the next frame.
    AfxViewportScaler::RenderThread_OnPresent();

    // Diagnostic no-op unless MVM_RENDER_ENGINESIZE is active: arms the recording-side
    // viewport-owner probe once rendersystemdx11 is resident.
    Filmmaker::RenderViewportRecordProbe_EnsureInstalled();

    Filmmaker::RunFrame();

    g_CampathDrawer.OnRenderThread_Present();

    if(auto pRenderPassCommands = g_RenderCommands.RenderThread_GetCommands())
    {
        if(!pRenderPassCommands->BeforePresent.Empty()) {
            ID3D11Resource* pRenderTargetViewResource = nullptr;
            if(g_BeforeUiRT) {
                g_BeforeUiRT->GetResource(&pRenderTargetViewResource);
                if(pRenderTargetViewResource) {
                    ID3D11Texture2D * pTexture = nullptr;
                    if(SUCCEEDED(pRenderTargetViewResource->QueryInterface(__uuidof(ID3D11Texture2D),(void**)&pTexture))){
                        if(pTexture) {
                            pRenderPassCommands->OnBeforePresent(pTexture);
                            pTexture->Release();
                        }
                    }
                    pRenderTargetViewResource->Release();
                }
            }
        }
    }

    // CS2's native UI, last over the finished frame (after the BeforePresent captures, so a
    // recording never holds it): its blurred backdrop, then the panels.
    Filmmaker::NativeUi_RenderFrame(g_pDevice, g_pSwapChain);

    CapturePresentSnapshotIfRequested();
}

void After_Present() {
    RenderProgressScope progress(RenderPhase::AfterPresent);
    Filmmaker::SmokeAppearance::NextFrame();
    Filmmaker::Environment::NextFoliageFrame();
    Filmmaker::Environment::NextViewmodelFrame();
    if (g_RtVmCapturedThisPresent) {
        g_RtVmWriteSlot ^= 1;
        g_RtVmCapturedThisPresent = false;
    }
    Filmmaker::Environment::NextAnimatedCasterFrame();
    Filmmaker::Environment::NextNativeMaterialFrame();
    const bool needSunEnd = g_SunLocatorTouchedThisFrame || Filmmaker::LensSunLocator_Wanted();
    g_SunLocatorTouchedThisFrame = false;
    const bool needReap = g_HasRetiringCaptures.load(std::memory_order_acquire);
    if ((needSunEnd || needReap) && g_pDevice) {
        ID3D11DeviceContext* immediate = nullptr;
        g_pDevice->GetImmediateContext(&immediate);
        if (immediate) {
            if (needSunEnd) Filmmaker::LensSunLocator_EndFrame(immediate);
            if (needReap) ReapRetiringCaptures(immediate, false);
            immediate->Release();
        }
    }
    bool holdWorldRefAge = false;
    if(auto pRenderPassCommands = g_RenderCommands.RenderThread_GetCommands()) {
        holdWorldRefAge = pRenderPassCommands->HoldWorldRefAge;
        pRenderPassCommands->OnAfterPresent();
        pRenderPassCommands->OnAfterPresentOrContextLossReliable();
    }

    g_RenderCommands.RenderThread_EndFrame();
    if (!holdWorldRefAge) {
        AfxRenderPass::NoteRenderEnded();
        if (g_LiveWorldRefStoredToken.load(std::memory_order_relaxed) != 0) {
            AfxRenderPass::WorldReferenceView checkView{};
            if (!AfxRenderPass::WorldDepthReferenceSrv(checkView))
                g_LiveWorldRefStoredToken.store(0, std::memory_order_release);
        }
    }
    g_DepthCompositor.OnEndFrame();
    g_SmokeAbsorbance.OnEndFrame();
    Filmmaker::PostPassShared::EndPresent(g_BeforeUiFiredThisPresent);
    if (!g_NativeScopeDrawnThisPresent && (g_pScopeCompositeSource || g_pScopeCompositeTarget)) {
        if (++g_ScopeCompositeIdleFrames >= 120) ResetScopeCompositeTarget();
    }
    if (!g_EnvironmentFrame.active) {
        unsigned grace = g_EnvironmentGraceFrames.load(std::memory_order_relaxed);
        if (grace > 0) g_EnvironmentGraceFrames.store(grace - 1, std::memory_order_relaxed);
    }

	g_bInOwnDraw = false;

    if(g_BeforeUiRT) g_BeforeUiRT->Release();
    g_BeforeUiRT = nullptr;
    g_iDraw = -1;
    g_BeforeUiFiredThisPresent = false;
    g_EnvironmentCompositedThisPresent = false;
    g_NativeScopeDrawnThisPresent = false;
    Filmmaker::Environment::EndEnvironmentPresent();
    if (g_RtActive.load(std::memory_order_relaxed) || Filmmaker::RtLighting::RtLightingPipeline::Instance().IsInitialized()) {
        ID3D11DeviceContext* rtCtx = nullptr;
        if (g_pDevice) g_pDevice->GetImmediateContext(&rtCtx);
        if (rtCtx) {
            const bool rtWasOwn = g_bInOwnDraw;
            g_bInOwnDraw = true;
            Filmmaker::RtLighting::RtLightingPipeline::Instance().EndPresent(rtCtx);
            g_bInOwnDraw = rtWasOwn;
            rtCtx->Release();
        }
    }
    if (g_RtSyncARanThisPresent && g_RtHasCurrViewProj && g_RenderCommands.RenderThread_PassOrdinal() <= 0) {
        g_RtPrevViewProj = g_RtCurrViewProj;
        g_RtPrevInvViewProj = g_RtCurrInvViewProj;
        g_RtPrevCameraPos = g_RtCurrCameraPos;
        g_RtHasPrevViewProj = true;
    }
    g_RtHasCurrViewProj = false;
    AfxRtReleaseSyncATargets();
    g_RtSyncARanThisPresent = false;
    g_RtTonemapRanThisPresent = false;
    g_RtTonemapInterceptedThisPresent = false;
    g_WorldOverlayShaderBound = false;
    g_WorldOverlayIsPanorama = false;
    g_WorldTonemappedThisPresent = false;
    g_TonemapShaderBound = false;
    g_SniperScopeShaderBound = false;
    g_TonemapTarget = nullptr;
}

// Test launches only: "-mvmMaxFps 24" holds the game at that rate. CS2 itself ignores an fps_max
// under its 64 tick rate. A render job runs at full speed.
static void HoldTestFrameRate() {
    static const int s_maxFps = [] {
        const wchar_t* arg = wcsstr(GetCommandLineW(), L"-mvmMaxFps ");
        return arg ? _wtoi(arg + wcslen(L"-mvmMaxFps ")) : 0;
    }();
    if (s_maxFps <= 0 || Filmmaker::Render_IsJobActive()) return;
    using Clock = std::chrono::steady_clock;
    static Clock::time_point s_next{};
    const auto now = Clock::now();
    if (now < s_next) std::this_thread::sleep_until(s_next);
    s_next = (std::max)(now, s_next) + std::chrono::microseconds(1000000 / s_maxFps);
}

HRESULT STDMETHODCALLTYPE New_Present( void * This,
            /* [in] */ UINT SyncInterval,
            /* [in] */ UINT Flags) {

    if(
        g_RenderCommands.CurrentThreadIsRenderThread()
        && !g_bInOwnDraw
    ) {
        g_Present_LastSyncInterval = SyncInterval;
        g_Present_LastPresentFlags = Flags;
        // The engine's presenting chain is the live one (a recreated chain is picked up here).
        g_pSwapChain = (IDXGISwapChain *)This;

        Filmmaker::PixelStateLayer::Flush(Filmmaker::PixelStateLayer::End::Present);
        Before_Present();

        HRESULT result;
        {
            RenderProgressScope progress(RenderPhase::EnginePresent);
            result = g_Present_Suppress ? g_Present_LastResult : (g_Present_LastResult = g_OldPresent(This, SyncInterval, Flags));
            if (!g_Present_Suppress) NoteCompletedPresent(result, Flags);
        }
        
        After_Present();
        HoldTestFrameRate();

        return result;
    }

    const auto result = g_OldPresent(This,SyncInterval, Flags);
    NoteCompletedPresent(result, Flags);
    return result;
}


typedef HRESULT (STDMETHODCALLTYPE * CreateSwapChain_t)( void * This,
            /* [annotation][in] */ 
            _In_  IUnknown *pDevice,
            /* [annotation][in] */ 
            _In_  DXGI_SWAP_CHAIN_DESC *pDesc,
            /* [annotation][out] */ 
            _COM_Outptr_  IDXGISwapChain **ppSwapChain);

CreateSwapChain_t g_OldCreateSwapChain = nullptr;

typedef ULONG (STDMETHODCALLTYPE * SwapChainRelease_t)(void * This);
SwapChainRelease_t g_OldSwapChainRelease = nullptr;

ULONG STDMETHODCALLTYPE New_SwapChainRelease(void * This) {
    const bool tracked = (This != nullptr && g_pSwapChain == (IDXGISwapChain *)This);
    const ULONG refs = g_OldSwapChainRelease(This);
    if (tracked && refs == 0 && g_pSwapChain == (IDXGISwapChain *)This) {
        g_pSwapChain = nullptr;
    }
    return refs;
}

void EnsureSwapChainHooks(IDXGISwapChain * pSwapChain) {
    if (!pSwapChain) return;
    static std::mutex s_swapChainHookMutex;
    std::lock_guard<std::mutex> lock(s_swapChainHookMutex);
    void **vtable = *(void***)pSwapChain;
    const bool needPresent = (nullptr == g_OldPresent);
    const bool needRelease = (nullptr == g_OldSwapChainRelease);
    if (!needPresent && !needRelease) return;
    if (needPresent) g_OldPresent = (Present_t)vtable[8];
    if (needRelease) g_OldSwapChainRelease = (SwapChainRelease_t)vtable[2];
    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    if (needPresent) DetourAttach(&(PVOID&)g_OldPresent, New_Present);
    if (needRelease) DetourAttach(&(PVOID&)g_OldSwapChainRelease, New_SwapChainRelease);
    if (NO_ERROR != DetourTransactionCommit()) {
        if (needPresent) g_OldPresent = nullptr;
        if (needRelease) g_OldSwapChainRelease = nullptr;
        ErrorBox("Failed to detour IDXGISwapChain::Present/Release.");
    }
}

HRESULT STDMETHODCALLTYPE New_CreateSwapChain( void * This,
            /* [annotation][in] */ 
            _In_  IUnknown *pDevice,
            /* [annotation][in] */ 
            _In_  DXGI_SWAP_CHAIN_DESC *pDesc,
            /* [annotation][out] */ 
            _COM_Outptr_  IDXGISwapChain **ppSwapChain) {
    // MEASURED 2026-08-01: enlarging the backbuffer here DOES work (DXGI reports STRETCH, so a
    // 2560x1440 backbuffer presented fine into a 1600x1200 window) but buys nothing -- the scene
    // render target that the recorder actually captures stayed at the video-mode size, so the
    // bigger backbuffer only upscaled. The override was removed; the request is still logged
    // because it is the cheapest evidence of what size the engine asks for at startup.
    if(pDesc && Filmmaker::MvmDebugLog_Active()) {
        Filmmaker::MvmDebugLog_LinefAlways("render.res",
            "CreateSwapChain request %ux%u fmt=%d buffers=%u effect=%d flags=0x%x windowed=%d",
            pDesc->BufferDesc.Width, pDesc->BufferDesc.Height, (int)pDesc->BufferDesc.Format,
            pDesc->BufferCount, (int)pDesc->SwapEffect, pDesc->Flags, pDesc->Windowed ? 1 : 0);
    }

    // Earliest point at which the D3D device exists in a form we can reach: attach the
    // render-target creation probe here, BEFORE the engine builds its scene targets (attaching
    // later, when the swapchain backbuffer RTV appears, was measured to be too late to catch them).
    if(pDevice) {
        ID3D11Device * pD3D11Device = nullptr;
        if(SUCCEEDED(pDevice->QueryInterface(__uuidof(ID3D11Device), (void**)&pD3D11Device)) && pD3D11Device) {
            Filmmaker::RenderTargetProbe_AttachDevice(pD3D11Device);
            pD3D11Device->Release();
        }
    }

    HRESULT result = g_OldCreateSwapChain(This, pDevice, pDesc, ppSwapChain);

    if(SUCCEEDED(result) && ppSwapChain && *ppSwapChain) {
        // The vtable slot is shared by every factory in the process, so overlays and hook libraries
        // (Discord, Steam overlay, ...) creating a throwaway swap chain to find Present land here too.
        // Adopting one of those left g_pSwapChain dangling once it was released, and the next
        // CreateRenderTargetView called GetBuffer on freed memory (crash report 2026-10-13, Steam
        // overlay + DiscordHook64). Only the game window's chain is ours; New_Present resyncs it.
        wchar_t windowClass[32] = {};
        if(pDesc && pDesc->OutputWindow && GetClassNameW(pDesc->OutputWindow, windowClass, 32) && 0 == wcscmp(windowClass, L"SDL_app"))
            g_pSwapChain = *ppSwapChain;
        else if(Filmmaker::MvmDebugLog_Active())
            Filmmaker::MvmDebugLog_LinefAlways("render.res", "CreateSwapChain from another window class '%ls' not adopted", windowClass);
        EnsureSwapChainHooks(*ppSwapChain);
    }

    return result;
}

HRESULT WINAPI New_CreateDXGIFactory(REFIID riid, _COM_Outptr_ void **ppFactory);
HRESULT WINAPI New_CreateDXGIFactory1(REFIID riid, _COM_Outptr_ void **ppFactory);

CAfxImportFuncHook<HRESULT(WINAPI*)(REFIID riid, _COM_Outptr_ void **ppFactory)> g_Import_rendersystemdx11_dxgi_CreateDXGIFactory("CreateDXGIFactory", &New_CreateDXGIFactory);
CAfxImportFuncHook<HRESULT(WINAPI*)(REFIID riid, _COM_Outptr_ void **ppFactory)> g_Import_rendersystemdx11_dxgi_CreateDXGIFactory1("CreateDXGIFactory1", &New_CreateDXGIFactory1);

CAfxImportDllHook g_Import_rendersystemdx11_dxgi("dxgi.dll", CAfxImportDllHooks({
	&g_Import_rendersystemdx11_dxgi_CreateDXGIFactory,
    &g_Import_rendersystemdx11_dxgi_CreateDXGIFactory1
    }));

HRESULT WINAPI New_CreateDXGIFactory(REFIID riid, _COM_Outptr_ void **ppFactory) {
    HRESULT result = g_Import_rendersystemdx11_dxgi_CreateDXGIFactory.GetTrueFuncValue()(riid, ppFactory);

    if(SUCCEEDED(result) && ppFactory && *ppFactory
        && ( __uuidof(IDXGIFactory4) == riid || __uuidof(IDXGIFactory) == riid )
        && nullptr == g_OldCreateSwapChain) {
            void **vtable = *(void***)*ppFactory;
            AfxDetourPtr(&(vtable[10]),New_CreateSwapChain,(PVOID*)&g_OldCreateSwapChain);
        }
        
    return result;
}

HRESULT WINAPI New_CreateDXGIFactory1(REFIID riid, _COM_Outptr_ void **ppFactory) {
    HRESULT result = g_Import_rendersystemdx11_dxgi_CreateDXGIFactory1.GetTrueFuncValue()(riid, ppFactory);

    if(SUCCEEDED(result) && ppFactory && *ppFactory
        && ( __uuidof(IDXGIFactory4) == riid || __uuidof(IDXGIFactory) == riid )
        && nullptr == g_OldCreateSwapChain) {
            void **vtable = *(void***)*ppFactory;
            AfxDetourPtr(&(vtable[10]),New_CreateSwapChain,(PVOID*)&g_OldCreateSwapChain);
        }
        
    return result;
}

typedef bool (__fastcall * CRenderDeviceBase_Present_t)(
    void * This, void * Rdx, void * R8d, void * R9d, void * Stack0, void * Stack1, void * Stack2, void * Stack3, void * Stack4);

CRenderDeviceBase_Present_t g_Old_CRenderDeviceBase_Present = nullptr;


CAfxCapture * g_ActiveCapture = nullptr;


bool __fastcall New_CRenderDeviceBase_Present(
    void * This, void * Rdx, void * R8d, void * R9d, void * Stack0, void * Stack1, void * Stack2, void * Stack3, void * Stack4);

/*
std::string g_ViewName("Player 0");
std::string g_ViewPass("GameOverlay");

struct {
    std::shared_timed_mutex m_Mutex;
    std::map<DWORD, ViewPasses_s> m_ThreadToViewPasses;
} g_RenderLayer;

typedef void (__fastcall * Unk_SceneSystem_RenderLayer_t)(void * pThisCSceneSystem,void * param_2,void * pCSceneLayer);
Unk_SceneSystem_RenderLayer_t g_Old_Unk_SceneSystem_RenderLayer = nullptr;
void __fastcall New_Unk_SceneSystem_RenderLayer(void * pThisCSceneSystem,void * param_2,void * pCSceneLayer) {

    int iWaitEventId = *(int*)((unsigned char*)pThisCSceneSystem + 0x30);
    int iLayersLeft = *(int*)((unsigned char*)pThisCSceneSystem+0x48);
    bool bWillSubmitDisplayLists = 2 == iLayersLeft;
    void * pCSceneView = *(void**)((unsigned char *)pCSceneLayer+0x6d0);
    auto fnGetViewLayerName = (const char * (__fastcall *)(void * This))(*(void***)pCSceneView)[0];
    const char * pszViewName = fnGetViewLayerName(pCSceneView);
    const char* pszViewPass = (const char*)pCSceneLayer + 0x4a0;
    unsigned int flags = *(unsigned int *)((unsigned char*)pCSceneLayer + 0x48);
    bool bDepthPassNotShadedPass = 0 != (flags & 0x1000000);
    bool bFullSortNotBatchSort = 0 != (flags & 0x1);

    ViewPass_e viewPass = ViewPass_e::None;
    if(0 == strcmp(pszViewPass, g_ViewPass.c_str()) && 0 == strcmp(pszViewName, g_ViewName.c_str()) && bFullSortNotBatchSort && !bDepthPassNotShadedPass) {
        viewPass = ViewPass_e::BeforeGameOverlay;
    }

    DWORD currentThreadId = 0;
    {
        std::unique_lock<std::shared_timed_mutex> lock(g_RenderLayer.m_Mutex);
        g_RenderLayer.m_ThreadToViewPasses[currentThreadId].Queue.push(viewPass);
    }

    g_Old_Unk_SceneSystem_RenderLayer(pThisCSceneSystem, param_2, pCSceneLayer);
}

typedef void(__fastcall* Unk_SceneSystem_SubmitLayers_t)(void* pThisCSceneSystem, void* param_2);
Unk_SceneSystem_SubmitLayers_t g_Old_Unk_SceneSystem_SubmitLayers = nullptr;
void __fastcall New_Unk_SceneSystem_SubmitLayers(void * pThisCSceneSystem,void * param_2) {
    int iBeforeGameOverlayPassCount = -1;
    int passCount = -1;
    {
        std::shared_lock<std::shared_timed_mutex> lock(g_CurrentLayer.m_Mutex);
        auto it = g_CurrentLayer.m_WaitEventIdToViewPasses.find(iWaitEventId);
        if (it != g_CurrentLayer.m_WaitEventIdToViewPasses.end()) {
            auto & viewPasses = it->second;
            while(!viewPasses.Queue.empty()) {
                passCount++;
                if(viewPasses.Queue.front() == ViewPass_e::BeforeGameOverlay) iBeforeGameOverlayPassCount = passCount;
                viewPasses.Queue.pop();
            }
        }
    }

    DWORD currentThreadId;
    if(iBeforeGameOverlayPassCount != -1) {
        currentThreadId = GetCurrentThreadId();
        std::unique_lock<std::shared_timed_mutex> lock(g_CurrentScene.m_Mutex);
        g_CurrentScene.m_ThreadIdToViewPassCount[currentThreadId] = iBeforeGameOverlayPassCount;
    }

    g_Old_Unk_SceneSystem_SubmitLayers(pThisCSceneSystem,param_2);
}*/

typedef unsigned char* (__fastcall* SceneSystem_CreateRenderContextPtr1_t)(unsigned char * param_1, unsigned char param_2, void* pDevice, void * param_4, const char * fmt, ...);
SceneSystem_CreateRenderContextPtr1_t g_Old_SceneSystem_CreateRenderContextPtr1;

extern CConsolePrinter * g_ConsolePrinter;
extern advancedfx::Con_Printf_t Tier0_Message;

class CRenderSystemConsolePrint : public IRenderThreadCallback {
public:
    CRenderSystemConsolePrint(int nr, const char* fmt, va_list args)
        : m_Nr(nr), m_Fmt(fmt)
    {
        size_t m_Print_MemorySize = 0;
        m_Print_Memory = (char*)malloc(sizeof(char) * 63);
        if (nullptr != m_Print_Memory) m_Print_MemorySize = 63;
        else return;
        int chars = vsnprintf(m_Print_Memory, m_Print_MemorySize, fmt, args);
        if (chars < 0) return;
        if (chars >= m_Print_MemorySize) {
            m_Print_Memory = (char*)realloc(m_Print_Memory, sizeof(char) * (chars + 1));
            if (nullptr != m_Print_Memory) m_Print_MemorySize = chars + 1;
            else return;
            vsnprintf(m_Print_Memory, m_Print_MemorySize, fmt, args);
        }
    }

    ~CRenderSystemConsolePrint() {
        if(m_Print_Memory) free(m_Print_Memory);
    }

    virtual void OnCallback(void) {
        advancedfx::Message("AFXDEBUG CreateRenderContextPtr%i(%s):%s\n", m_Nr, m_Fmt, m_Print_Memory ? m_Print_Memory : "");
        delete this;
    }

    int m_Nr;
    const char * m_Fmt;
    char* m_Print_Memory = nullptr;

};

/* Typical print on de_mirage:
AFXDEBUG CreateRenderContextPtr2(#%s/SetupView):#Player 0/SetupView
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#ParticleSunShadow0/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr2(#%s/SetupView):#CSM0 "(unnamed)" (MIXED)/SetupView
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#CSM0 "(unnamed)" (MIXED)/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr2(#%s/SetupView):#CSM1 "(unnamed)" (MIXED)/SetupView
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#CSM1 "(unnamed)" (MIXED)/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr2(#%s/SetupView):#CSM2 "(unnamed)" (MIXED)/SetupView
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#CSM2 "(unnamed)" (MIXED)/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr2(#%s/SetupView):#CSM3 "(unnamed)" (MIXED)/SetupView
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#CSM3 "(unnamed)" (MIXED)/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#Player 0/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr2(#%s/SetupGpuCull):#Player 0/SetupGpuCull
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/Clear Color Depth Stencil/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/ParticleShadowsCollectParticle/LayerClear
AFXDEBUG CreateRenderContextPtr2(#%s/SetupView):#Csgo3DSkyboxView/SetupView
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#Csgo3DSkyboxView/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/StencilClear/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/ClearSmokeTargets (4)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/ClearSmokeTargets (2)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/Translucent Forward (MBOIT(1) Smoke 1/4)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/Translucent Forward (MBOIT(1) Smoke 1/2)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/ClearSmokeTargets (1)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/Translucent Forward (MBOIT(1) Translucent 1/2)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/Translucent Forward (MBOIT(2) Smoke 1/4)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/Translucent Forward (MBOIT(2) Smoke 1/2)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/Translucent Forward (MBOIT(2) Translucent 1/2)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/WaterEffects/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/EffectsOpaque/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/EffectsBloom (Pass 2)/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/%s/LayerClear):#Player 0/ClearSmokeTargets/LayerClear
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#CSGOHud/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#CSGOMainMenu/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#CSGOLoadingScreen/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#CSGOPopups/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr1(#%s/SetupLightsAndViewConstants):#PanoramaEngineConsole/SetupLightsAndViewConstants
AFXDEBUG CreateRenderContextPtr2(SubmitAllDisplayLists):SubmitAllDisplayLists
*/

// CRenderContextDx11_SoftwareCommandList::QueueCallback vtable index.
//
// This is how every render-thread callback gets registered -- including the one that drives
// Before_Present(), i.e. Filmmaker::RunFrame(). Getting it wrong is silently catastrophic: the
// callback is never queued (so the whole render-thread pump stops: no demo scans, no FX
// precache, no campath drawer) AND some other virtual on the command list gets called with a
// callback pointer as its argument, corrupting render-command state.
//
// Moved 140 -> 142 in CS2 build 14172 (advancedfx "Fix CSoftwareComandList QueueCallback
// offset"). If the render pump ever goes silent again after a game update, check this first --
// "mirv_filmmaker pumpstatus" reports a render-pump count of 0 when it is wrong.

unsigned char * __fastcall New_SceneSystem_CreateRenderContextPtr1(unsigned char * param_1, unsigned char param_2, void* pDevice, void * param_4, const char * fmt, ...) {

    // It would be possible to pass vararg on with asm trampoline, but it seems unused?
    unsigned char * result = g_Old_SceneSystem_CreateRenderContextPtr1(param_1,param_2,pDevice,param_4,"Hooked by HLAE / advancedfx.org, if you happen to actually see this please file a bug report, please!");

    //TODO: string comparison is expensive, consider to check string address instead.

    if(g_iRenderContextDebug) {
        const char * saveFmt = fmt ? fmt : "[nullptr]";

		// rendersystemdx11.dll
		// vtable for CRenderContextDx11
		// find fn with "CRenderContextDx11::EndQuery - Bad query or D3D device\n"
		// then in vtable the one we need is 15 indexes later
		// it starts like this
		// 
		// {
		// undefined8 *puVar1;
		// void *pvVar2;
		// undefined8 uVar3;
		// undefined4 uStack_24;
		// undefined4 uStack_14;
		//
		// if ((*(int *)(param_1 + 0x428) - *(int *)(param_1 + 0x420)) + -0x10 < 0x10) {
		//   pvVar2 = CUtlMemoryPoolBase::Alloc((CUtlMemoryPoolBase *)&DAT_180493000);
		//   if (*(longlong *)(param_1 + 0x418) == 0) {
		//     uVar3 = FUN_180014600();
		//     *(undefined8 *)(param_1 + 0x418) = uVar3;
		//     FUN_180014860(uVar3);
		//     (**(code **)**(undefined8 **)(param_1 + 0x410))
		//               (*(undefined8 **)(param_1 + 0x410),*(undefined8 *)(param_1 + 0x418));
		//   }

        if (void* pCRenderContextDx11_SoftwareCommandList = *(void**)param_1) {
            auto fnQueueCallback = (void(__fastcall*)(void* pCRenderConStextDx11_SoftwareCommandList, void* pCallback))(*(void***)pCRenderContextDx11_SoftwareCommandList)[g_SoftwareCommandList_QueueCallback_Offset];
            va_list args;
            va_start(args, fmt);
            fnQueueCallback(pCRenderContextDx11_SoftwareCommandList, new CRenderSystemConsolePrint(1, saveFmt,args));
            va_end(args);
        }
    }

    if (fmt && 0 == strcmp("#%s/%s/LayerClear", fmt)) {
        va_list args;
        va_start(args, fmt);
        const char * pszArg0 = va_arg(args, const char *);
        const char * pszArg1 = va_arg(args, const char *);
        va_end(args);
        if(pszArg0 && 0 == strcmp("Player 0",pszArg0) && pszArg1) {
            if (0 == strcmp("Clear Color Depth Stencil", pszArg1)) {
                if (void* pCRenderContextDx11_SoftwareCommandList = *(void**)param_1) {
                    auto fnQueueCallback = (void(__fastcall*)(void* pCRenderContextDx11_SoftwareCommandList, void* pCallback))(*(void***)pCRenderContextDx11_SoftwareCommandList)[g_SoftwareCommandList_QueueCallback_Offset];
                    fnQueueCallback(pCRenderContextDx11_SoftwareCommandList, new CAfxRenderCallbackBeforeClear());
                }
            }
            else if (0 == strcmp("ClearSmokeTargets (4)", pszArg1)) {
                if (void* pCRenderContextDx11_SoftwareCommandList = *(void**)param_1) {
                    auto fnQueueCallback = (void(__fastcall*)(void* pCRenderContextDx11_SoftwareCommandList, void* pCallback))(*(void***)pCRenderContextDx11_SoftwareCommandList)[g_SoftwareCommandList_QueueCallback_Offset];
                    fnQueueCallback(pCRenderContextDx11_SoftwareCommandList, new CAfxRenderCallbackBeforeMaybeDrawSmoke());
                }
            }
            else if (0 == strcmp("ClearSmokeTargets", pszArg1)) {
                if (void* pCRenderContextDx11_SoftwareCommandList = *(void**)param_1) {
                    auto fnQueueCallback = (void(__fastcall*)(void* pCRenderContextDx11_SoftwareCommandList, void* pCallback))(*(void***)pCRenderContextDx11_SoftwareCommandList)[g_SoftwareCommandList_QueueCallback_Offset];
                    fnQueueCallback(pCRenderContextDx11_SoftwareCommandList, new CAfxRenderCallbackAfterMaybeSmokeDrawn());
                }
            }
        }
    }  
    else if(fmt && 0 == strcmp("#%s/SetupLightsAndViewConstants",fmt)) {
        va_list args;
        va_start(args, fmt);
        const char * pszArg0 = va_arg(args, const char *);
        va_end(args);
        if(pszArg0 && 0 == strcmp("CSGOHud",pszArg0)) {
            if (void* pCRenderContextDx11_SoftwareCommandList = *(void**)param_1) {
                auto fnQueueCallback = (void(__fastcall*)(void* pCRenderContextDx11_SoftwareCommandList, void* pCallback))(*(void***)pCRenderContextDx11_SoftwareCommandList)[g_SoftwareCommandList_QueueCallback_Offset];
                fnQueueCallback(pCRenderContextDx11_SoftwareCommandList, new CAfxRenderCallbackBeforeUi());
            }
        }
    }


    return result;
}

typedef unsigned char* (__fastcall* SceneSystem_CreateRenderContextPtr2_t)(unsigned char* param_1, unsigned char param_2, void* pDevice, const char * fmt, ...);
SceneSystem_CreateRenderContextPtr2_t g_Old_SceneSystem_CreateRenderContextPtr2 = nullptr;
unsigned char * __fastcall New_SceneSystem_CreateRenderContextPtr2(unsigned char *param_1,unsigned char param_2, void* pDevice, const char * fmt, ...) {

    // It would be possible to pass vararg on with asm trampoline, but it seems unused?
    unsigned char * result = g_Old_SceneSystem_CreateRenderContextPtr2(param_1, param_2,pDevice,"Hooked by HLAE / advancedfx.org, if you happen to actually see this please file a bug report, please!");

    if (fmt && 0 == strcmp(fmt, "UpdateBuffers")) {
        if (void* pCRenderContextDx11_SoftwareCommandList = *(void**)param_1) {
            auto fnQueueCallback = (void(__fastcall*)(void* pCRenderContextDx11_SoftwareCommandList, void* pCallback))(*(void***)pCRenderContextDx11_SoftwareCommandList)[g_SoftwareCommandList_QueueCallback_Offset];
            fnQueueCallback(pCRenderContextDx11_SoftwareCommandList, new CAfxRenderCallbackUpdateBuffers());
        }
    }

    if(g_iRenderContextDebug) {
        const char * saveFmt = fmt ? fmt : "[nullptr]";

        if (void* pCRenderContextDx11_SoftwareCommandList = *(void**)param_1) {
            auto fnQueueCallback = (void(__fastcall*)(void* pCRenderContextDx11_SoftwareCommandList, void* pCallback))(*(void***)pCRenderContextDx11_SoftwareCommandList)[g_SoftwareCommandList_QueueCallback_Offset];
            va_list args;
            va_start(args, fmt);
            fnQueueCallback(pCRenderContextDx11_SoftwareCommandList, new CRenderSystemConsolePrint(2, saveFmt, args));
            va_end(args);
        }
    }

    return result;
}

/*
std::string g_ObjectDesc("<unknown>");

void On_CSceneSystem_RenderQueueElement(void * pCSceneObjectDesc, void * pCRenderContextDx11_SoftwareCommandList) {
           
    auto fnGetSceneObjectName = (const char* (__fastcall*)(void* pCSceneObjectDesc))(*(void***)pCSceneObjectDesc)[0];
    const char * pszSceneObjectName = fnGetSceneObjectName(pCSceneObjectDesc);
    advancedfx::Message("AFX: RenderQueueElement: %s\n",pszSceneObjectName);

    if (0 == strcmp(pszSceneObjectName, g_ObjectDesc.c_str())) {
        auto fnQueueCallback = (void(__fastcall*)(void* pCRenderContextDx11_SoftwareCommandList, void* pCallback))(*(void***)pCRenderContextDx11_SoftwareCommandList)[136];
        fnQueueCallback(pCRenderContextDx11_SoftwareCommandList, new CAfxRenderCallbackBeforeUi());
    }

    // Execute the original function call we detoured:
    auto fnRenderElement = (void(__fastcall*)(void* This, void* pCRenderContextDx11_SoftwareCommandList))(*(void***)pCSceneObjectDesc)[10];
    fnRenderElement(pCSceneObjectDesc, pCRenderContextDx11_SoftwareCommandList);
}
*/
CAfxImportsHook g_Import_rendersystemdx11(CAfxImportsHooks({
	&g_Import_rendersystemdx11_dxgi
    }));

// RenderDoc rewrites rendersystemdx11's dxgi imports after we patched them (it patches a module's imports
// when that module loads, which is after our load hook ran). The engine then reaches RenderDoc's
// CreateDXGIFactory directly, g_pSwapChain is never set and every per-device setup keyed on it (viewport
// scaler, campath drawer, environment) stays idle. Patch again on later library loads until the factory
// hook has fired; this must stay above RenderDoc so the swap chain and back buffer we compare are its wrapped ones.
void RenderSystemDX11_ReassertImports() {
    if (g_OldCreateSwapChain) return;
    static std::mutex s_mutex;
    std::lock_guard<std::mutex> lock(s_mutex);
    if (HMODULE rendersystem = GetModuleHandleW(L"rendersystemdx11.dll")) g_Import_rendersystemdx11.Apply(rendersystem);
}

#define STRINGIZE(x) STRINGIZE2(x)
#define STRINGIZE2(x) #x
#define MkErrStr(file,line) "Problem in " file ":" STRINGIZE(line)

void Hook_RenderSystemDX11(void * hModule) {
    static bool firstRun = true;

    if(firstRun) {
        firstRun = false;

        if(g_Import_rendersystemdx11.Apply((HMODULE)hModule)) {
            // We have to detour it in-place, because it can be called from elsewhere:
            if(HMODULE hD3D11Dll = GetModuleHandleA("d3d11.dll")) {
                if(g_Old_D3D11CreateDevice = (D3D11CreateDevice_t)GetProcAddress(hD3D11Dll,"D3D11CreateDevice")) {
                    DetourTransactionBegin();
                    DetourUpdateThread(GetCurrentThread());
                    DetourAttach(&(PVOID&)g_Old_D3D11CreateDevice, New_D3D11CreateDevice);
                    if(NO_ERROR == DetourTransactionCommit()) {
                    } else ErrorBox("Failed to hook D3D11CreateDevice.");
                } else ErrorBox("Failed to get D3D11CreateDevice address.");
            } else ErrorBox("Failed to get d3d11.dll module handle.");
        } else ErrorBox("Failed rendersystemdx11 import hooks.");

        Afx::BinUtils::MemRange textRange = Afx::BinUtils::MemRange::FromEmpty();
        Afx::BinUtils::MemRange dataRange = Afx::BinUtils::MemRange::FromEmpty();
        {
            Afx::BinUtils::ImageSectionsReader sections((HMODULE)hModule);
            if(!sections.Eof()) {
                textRange = sections.GetMemRange();
                sections.Next();
                if(!sections.Eof()){
                    dataRange = sections.GetMemRange();
                }
            }
        }

        // CRenderDeviceBase::Present
        //
        // Function jmps into a function that references string "CRenderDeviceBase::Present(640):".
        if(void ** vtable = (void**)Afx::BinUtils::FindClassVtable((HMODULE)hModule,".?AVCRenderDeviceDx11@@", 0, 0x0)) {
            AfxDetourPtr(&(vtable[16]),New_CRenderDeviceBase_Present,(PVOID*)&g_Old_CRenderDeviceBase_Present);
        } else ErrorBox(MkErrStr(__FILE__, __LINE__));
    }

}

void Hook_SceneSystem(void * hModule) {
    static bool firstRun = true;

    if(firstRun) {
        firstRun = false;

		Afx::BinUtils::ImageSectionsReader sections((HMODULE)hModule);
		Afx::BinUtils::MemRange textRange = sections.GetMemRange();

        // See FUN_1800f1b30 Docs/notes_cs2/sc_dump_lists.txt.
        /*{
            Afx::BinUtils::MemRange result = FindPatternString(textRange, "48 8b c4 4c 89 40 18 48 89 50 10 48 89 48 08 55 53 57 48 8d a8 08 fe ff ff 48 81 ec e0 02 00 00");
            if (!result.IsEmpty()) {
                g_Old_Unk_SceneSystem_RenderLayer = (Unk_SceneSystem_RenderLayer_t)result.Start;	
                DetourTransactionBegin();
                DetourUpdateThread(GetCurrentThread());
                DetourAttach(&(PVOID&)g_Old_Unk_SceneSystem_RenderLayer, New_Unk_SceneSystem_RenderLayer);
                if(NO_ERROR != DetourTransactionCommit())
                    ErrorBox(MkErrStr(__FILE__, __LINE__));
            }
            else
                ErrorBox(MkErrStr(__FILE__, __LINE__));
        }*/

        // See FUN_1800f8780 Docs/notes_cs2/sc_dump_lists.txt.
        /* {
            Afx::BinUtils::MemRange result = FindPatternString(textRange, "48 89 5c 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8d 6c 24 d9 48 81 ec a0 00 00 00 4c 8b fa 48 8b d9 e8 ?? ?? ?? ??");
            if (!result.IsEmpty()) {
                g_Old_Unk_SceneSystem_SubmitLayers = (Unk_SceneSystem_SubmitLayers_t)result.Start;	
                DetourTransactionBegin();
                DetourUpdateThread(GetCurrentThread());
                DetourAttach(&(PVOID&)g_Old_Unk_SceneSystem_SubmitLayers, New_Unk_SceneSystem_SubmitLayers);
                if(NO_ERROR != DetourTransactionCommit())
                    ErrorBox(MkErrStr(__FILE__, __LINE__));
            }
            else
                ErrorBox(MkErrStr(__FILE__, __LINE__));
        }*/

        // Second reference to "WARNING: Trying to create a CRenderContextPtr without a valid context.\n" (fn with 4+1 params)
        {
            Afx::BinUtils::MemRange result = FindPatternString(textRange, "40 53 56 57 48 83 ec 20 49 8b 00 49 8b d8 48 8b f9 45 33 c0 48 8b cb 49 8b f1 ff 90 e8 01 00 00");
            if (!result.IsEmpty()) {
                g_Old_SceneSystem_CreateRenderContextPtr1 = (SceneSystem_CreateRenderContextPtr1_t)result.Start;	
                DetourTransactionBegin();
                DetourUpdateThread(GetCurrentThread());
                DetourAttach(&(PVOID&)g_Old_SceneSystem_CreateRenderContextPtr1, New_SceneSystem_CreateRenderContextPtr1);
                if(NO_ERROR != DetourTransactionCommit())
                    ErrorBox(MkErrStr(__FILE__, __LINE__));
            }
            else
                ErrorBox(MkErrStr(__FILE__, __LINE__));
        }

        // See FUN_18004aff0 Docs/notes_cs2/sc_dump_lists.txt.
        // Second reference to "WARNING: Trying to create a CRenderContextPtr without a valid context.\n"
        {
            Afx::BinUtils::MemRange result = FindPatternString(textRange, "40 55 53 57 48 8D 6C 24 ?? 48 81 EC ?? ?? ?? ?? 80 65 ?? ?? 33 C0");
            if (!result.IsEmpty()) {
                g_Old_SceneSystem_CreateRenderContextPtr2 = (SceneSystem_CreateRenderContextPtr2_t)result.Start;	
                DetourTransactionBegin();
                DetourUpdateThread(GetCurrentThread());
                DetourAttach(&(PVOID&)g_Old_SceneSystem_CreateRenderContextPtr2, New_SceneSystem_CreateRenderContextPtr2);
                if(NO_ERROR != DetourTransactionCommit())
                    ErrorBox(MkErrStr(__FILE__, __LINE__));
            }
            else
                ErrorBox(MkErrStr(__FILE__, __LINE__));
        }
        

        // See "WE WANT TO DETOUR ABOUT HERE" in FUN_1800f8780 in Docs/notes_cs2/sc_dump_lists.txt.
        /*
                             LAB_1800f8a80                                   XREF[1]:     1800f8af7(j)  
       1800f8a80 8b c7           MOV        EAX,EDI
       1800f8a82 48 c1 e8 10     SHR        RAX,0x10
       1800f8a86 48 8d 0c 40     LEA        RCX,[RAX + RAX*0x2]
       1800f8a8a 48 8b 83        MOV        RAX,qword ptr [RBX + 0xb10]
                 10 0b 00 00
       1800f8a91 48 8d 14 c8     LEA        RDX,[RAX + RCX*0x8]
       1800f8a95 0f b7 cf        MOVZX      ECX,DI
       1800f8a98 48 8b 42 08     MOV        RAX,qword ptr [RDX + 0x8]
       1800f8a9c 48 03 c9        ADD        RCX,RCX
// BEGIN DETOUR       
       1800f8a9f 48 8b d6        MOV        RDX,RSI
       1800f8aa2 48 8b 4c        MOV        RCX,qword ptr [RAX + RCX*0x8 + 0x8]
                 c8 08
       1800f8aa7 48 8b 01        MOV        RAX,qword ptr [RCX]
       1800f8aaa ff 50 50        CALL       qword ptr [RAX + 0x50]
// END DETOUR
       1800f8aad 4c 63 8b        MOVSXD     R9,dword ptr [RBX + 0xb08]
                 08 0b 00 00        
        */
        /*{
            Afx::BinUtils::MemRange result = FindPatternString(textRange, "8b c7 48 c1 e8 10 48 8d 0c 40 48 8b 83 10 0b 00 00 48 8d 14 c8 0f b7 cf 48 8b 42 08 48 03 c9 48 8b d6 48 8b 4c c8 08 48 8b 01 ff 50 50 4c 63 8b 08 0b 00 00");
            if (!result.IsEmpty()) {
                MdtMemBlockInfos mbis;
                MdtMemAccessBegin((LPVOID)(result.Start+0x1f), 14, &mbis);

                static LPVOID ptr2 = On_CSceneSystem_RenderQueueElement;
                LPVOID ptrPtr2 = &ptr2;
                size_t pCallAddress3 = result.Start+0x1f+14;
                static LPVOID ptr3 = (LPVOID)pCallAddress3;
                LPVOID ptrPtr3 = &ptr3;
                unsigned char asmCode2[32]={
                    0x48, 0x8b, 0xd6,               // MOV        RDX,RSI
                    0x48, 0x8b, 0x4c, 0xc8, 0x08,   // MOV        RCX,qword ptr [RAX + RCX*0x8 + 0x8]

				    0x48, 0xb8, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, // mov rax, qword addr
				    0xff, 0x10, // call    qword ptr [rax] // call our function

                    0x48, 0xb8, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, // mov rax, qword addr
                    0xff, 0x20 // jmp [rax] // back to where to continue
                };
                memcpy(&asmCode2[10], &ptrPtr2, sizeof(LPVOID));
                memcpy(&asmCode2[22], &ptrPtr3, sizeof(LPVOID));

                LPVOID pTrampoline = MdtAllocExecuteableMemory(32);
                memcpy(pTrampoline, asmCode2, 32);

                unsigned char asmCode[14]={
                    0x48, 0xba, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, // mov rdx, qword addr
                    0xff, 0x22, // jmp [rdx]
                    0x90, // nop
                    0x90 // nop
                };
                static LPVOID ptr = pTrampoline;
                LPVOID ptrPtr = &ptr;
                memcpy(&asmCode[2], &ptrPtr, sizeof(LPVOID));

                memcpy((LPVOID)(result.Start+0x1f), asmCode, 14);
                MdtMemAccessEnd(&mbis);
            }
            else
                ErrorBox(MkErrStr(__FILE__, __LINE__));
        }*/
    }
}

namespace AfxViewportScaler {
    bool IsWorldReloading();
    void RequestScrubCacheRelease();
}

void EndCapture() {
    if(g_ActiveCapture) {
        CAfxCapture * capture = g_ActiveCapture;
        g_ActiveCapture = nullptr;
        ScheduleCaptureRetirement(capture);
    }
}

void CreateCapture(class advancedfx::COutVideoStreamCreator* pOutVideoStreamCreator) {
    EndCapture();
    g_ActiveCapture = new CAfxCapture(pOutVideoStreamCreator, CAfxCapture::CaptureType_Default);
}

advancedfx::CGrowingBufferPoolThreadSafe g_ImageBufferPool;

SOURCESDK::CS2::ConVarHandle Unlock_smoke_volume_lod_ratio_change() {
    static SOURCESDK::CS2::ConVarHandle firstResult;
    static bool bDone = false;
    if (bDone) return firstResult;
    bDone = true;

    for (size_t i = 0; i < 65536; i++)
    {
        SOURCESDK::CS2::Cvar_s* cvar = SOURCESDK::CS2::g_pCVar->GetCvar(i);
        if (nullptr == cvar) break;
        if(nullptr == cvar->m_pszName || 0 != strcmp("smoke_volume_lod_ratio_change", cvar->m_pszName)) continue;
        cvar->m_nFlags &= ~(SOURCESDK::int64)(SOURCESDK_CS2_FCVAR_HIDDEN);
        firstResult.Set(i);
        break;
    }

    return firstResult;
}

float Update_smoke_volume_lod_ratio_change(float value) {
    SOURCESDK::CS2::CVValue_t oldValue = {};
    oldValue.m_flValue = value;

    auto handle = Unlock_smoke_volume_lod_ratio_change();
    if (handle.IsValid()) {
        if (SOURCESDK::CS2::Cvar_s* smoke_volume_lod_ratio_change = SOURCESDK::CS2::g_pCVar->GetCvar(handle.Get())) {
            if (smoke_volume_lod_ratio_change->m_Value.m_flValue != value) {
                oldValue.m_flValue = smoke_volume_lod_ratio_change->m_Value.m_flValue;                
                smoke_volume_lod_ratio_change->m_Value.m_flValue = value;
                SOURCESDK::CS2::g_pCVar->CallChangeCallback(handle, 0, &(smoke_volume_lod_ratio_change->m_Value), &oldValue);
            }
        }
    }
    
    return oldValue.m_flValue;
}

bool Update_r_csgo_mboit_force_mixed_resolution(bool value) {
    SOURCESDK::CS2::CVValue_t oldValue = {};
    oldValue.m_bValue = value;

    static SOURCESDK::CS2::ConVarHandle s_handle;
    if (!s_handle.IsValid() && SOURCESDK::CS2::g_pCVar)
        s_handle = SOURCESDK::CS2::g_pCVar->FindConVar("r_csgo_mboit_force_mixed_resolution", false);
    if (s_handle.IsValid() && SOURCESDK::CS2::g_pCVar) {
        if (SOURCESDK::CS2::Cvar_s* r_csgo_mboit_force_mixed_resolution = SOURCESDK::CS2::g_pCVar->GetCvar(s_handle.Get())) {
            if (r_csgo_mboit_force_mixed_resolution->m_Value.m_bValue != value) {
                oldValue.m_bValue = r_csgo_mboit_force_mixed_resolution->m_Value.m_bValue;
                r_csgo_mboit_force_mixed_resolution->m_Value.m_bValue = value;
                SOURCESDK::CS2::g_pCVar->CallChangeCallback(s_handle, 0, &(r_csgo_mboit_force_mixed_resolution->m_Value), &oldValue);
            }
        }
    }
    return oldValue.m_bValue;
}

void ClearSceneFliterSystemPolicies();

void SetupSceneFilterPolicies(const class CStreamSettings & settings);

static uint64_t SafeDemoFilePathHash() {
    __try {
        if (!g_pEngineToClient) return 0;
        const char* path = g_pEngineToClient->GetDemoFilePath();
        if (!path || !*path) return 0;
        uint64_t h = 14695981039346656037ULL;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(path); *p; ++p) {
            h ^= static_cast<uint64_t>(*p);
            h *= 1099511628211ULL;
        }
        return h ? h : 1ULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

class CAfxStreams : public advancedfx::IRecordStreamSettings {
public:
    bool m_CampathAutoSave = false;
	bool m_CamExport = false;
	bool m_CamExportSet = false;

    bool GetCampathAutosave() { return m_CampathAutoSave; }
    void SetCampathAutosave(bool value) { m_CampathAutoSave = value; }

	bool CamExport_get(void) { return m_CamExport;  }
	void CamExport_set(bool value) { m_CamExport = value;  }

    CAfxStreams() {
        m_RecordScreen = new CRecordScreen(false, advancedfx::CRecordingSettings::GetDefault());        
    }

	void ShutDown(void) {
        if(m_Shutdown) return;
        m_Shutdown = true;
        g_AfxStreamsShutDown.store(true, std::memory_order_release);
        RecordEnd();
        ReapRetiringCaptures(nullptr, true);
		delete m_RecordScreen;
        m_RecordScreen = nullptr;
    }    

    ~CAfxStreams(){
        ShutDown();
    }

    const char* GetRecordName() {
        return m_RecordName.c_str();
    }

    void SetRecordName(const char * value) {
        m_RecordName = value;
    }

    bool GetStartMovieWav() {
        return m_StartMovieWav;
    }

    void SetStartMovieWav(bool value) {
        m_StartMovieWav = value;
    }

    bool GetOverrideFps() {
        return m_OverrideFps;
    }

    void SetOverrideFps(bool value) {
        m_OverrideFps = value;
    }

    float GetOverrideFpsValue() {
        return m_OverrideFpsValue;
    }

    void SetOverrideFpsValue(float value) {
        m_OverrideFpsValue = value;
    }

    float GetOutputFpsOverride() {
        return m_OutputFpsOverride;
    }

    void SetOutputFpsOverride(float fps) {
        m_OutputFpsOverride = fps > 0.0f ? fps : 0.0f;
    }

	virtual bool GetStreamFolder(std::wstring& outFolder) const {
        outFolder = m_TakeDir;
        return true;
    }

    const wchar_t * GetTakeDir(void) const {
        return m_TakeDir.c_str();
    }

	virtual advancedfx::StreamCaptureType GetCaptureType() const {
        return m_StreamCaptureType;
    }

    virtual advancedfx::CGrowingBufferPoolThreadSafe * GetImageBufferPool() const {
        return &g_ImageBufferPool;
    }

    virtual bool GetFormatBmpNotTga() const {        
        return m_FormatBmpAndNotTga;
    }

    void SetFormatBmpNotTga(bool value) {
        m_FormatBmpAndNotTga = value;
    }

    void Console_RecordScreen(advancedfx::ICommandArgs* args);

    void Console_Add(advancedfx::ICommandArgs* args);
    void Console_Edit(advancedfx::ICommandArgs* args);
    void Console_Print();
    void Console_Remove(advancedfx::ICommandArgs* args);

    void Console_Edit_RenderCommands(std::list<std::list<std::string>> & commands, advancedfx::ICommandArgs* args);

    void RecordStart(bool waitOnPresent = false);
    void RecordEnd();

    bool GetRecording() const { return m_Recording.load(std::memory_order_acquire); }
	int GetRecordedSourceFrameCount() const { return m_RecordedSourceFrameCount.load(std::memory_order_acquire); }

    // See AfxStreams_RecordingCapturesAfterUi in the header. Computed at RecordStart and held
    // for the recording's lifetime, so the per-frame gate is a lock-free atomic read.
    bool GetRecordingCapturesAfterUi() const {
        return m_Recording.load(std::memory_order_acquire)
            && m_RecordingCapturesAfterUi.load(std::memory_order_acquire);
    }

    struct LiveWorldRefKey {
        uint64_t demoPathHash = 0;
        int demoTick = -1;
        uint32_t curtimeBits = 0;
        float worldToClip[16] = {};
        float proj[16] = {};
        uint64_t envGen = 0;
        uint64_t undoClock = 0;
        uint64_t pictureRev = 0;
        int sceneKeysRev = 0;
        uint32_t worldWarpGen = 0;
        uint32_t propsWindBits = 0;
        uint64_t targetRebuildGen = 0;

        bool operator==(const LiveWorldRefKey& o) const {
            return demoPathHash == o.demoPathHash
                && demoTick == o.demoTick
                && curtimeBits == o.curtimeBits
                && envGen == o.envGen
                && undoClock == o.undoClock
                && pictureRev == o.pictureRev
                && sceneKeysRev == o.sceneKeysRev
                && worldWarpGen == o.worldWarpGen
                && propsWindBits == o.propsWindBits
                && targetRebuildGen == o.targetRebuildGen
                && std::memcmp(worldToClip, o.worldToClip, sizeof(worldToClip)) == 0
                && std::memcmp(proj, o.proj, sizeof(proj)) == 0;
        }
    };

    void EngineThread_Prepare() {
        const bool recording = m_Recording.load(std::memory_order_relaxed);
		if (recording)
			m_RecordedSourceFrameCount.fetch_add(1, std::memory_order_release);
        m_RecordingExtraPassesIterator = m_RecordingExtraPasses.begin();
        const bool liveWorldRefWanted = !recording
            && (g_LiveWorldRefWanted.load(std::memory_order_acquire) || Filmmaker::EffectNodes::NeedsWorldDepthRef());

        if (!liveWorldRefWanted) {
            m_LiveWorldRefPending = false;
            m_LiveWorldRefReused = false;
            m_HaveLiveWorldRefKey = false;
            if (g_LiveWorldRefStoredToken.load(std::memory_order_relaxed) != 0)
                g_LiveWorldRefStoredToken.store(0, std::memory_order_release);
        } else {
            bool isDemoPaused = false;
            int demoTick = -1;
            if (g_pEngineToClient) {
                if (auto* demoFile = g_pEngineToClient->GetDemoFile()) {
                    isDemoPaused = demoFile->IsPlayingDemo() && demoFile->IsDemoPaused();
                    if (isDemoPaused) demoTick = demoFile->GetDemoTick();
                }
            }
            bool canReuse = false;
            LiveWorldRefKey key{};
            const uint64_t demoPathHash = isDemoPaused ? SafeDemoFilePathHash() : 0;
            const bool pauseCacheEligible = isDemoPaused
                && demoPathHash != 0
                && !AfxViewportScaler::IsWorldReloading()
                && !Filmmaker::Props_EditorBusy();
            if (pauseCacheEligible) {
                key.demoPathHash = demoPathHash;
                key.demoTick = demoTick;
                const float ct = g_MirvTime.curtime_get();
                std::memcpy(&key.curtimeBits, &ct, sizeof(key.curtimeBits));
                std::memcpy(key.worldToClip, g_WorldToScreenMatrix.m, sizeof(key.worldToClip));
                SOURCESDK::VMatrix projMatrix;
                g_EngineThread_ProjectionMatrix.Get(projMatrix);
                std::memcpy(key.proj, projMatrix.m, sizeof(key.proj));
                key.envGen = Filmmaker::Environment::SceneGeneration();
                key.undoClock = Filmmaker::g_sceneUndoClock.load(std::memory_order_relaxed);
                key.pictureRev = Filmmaker::FilmmakerSettings_PictureRevision();
                key.sceneKeysRev = Filmmaker::SceneKeys_Revision();
                key.worldWarpGen = Filmmaker::WorldWarp_SettingsGeneration();
                const float propsWind = Filmmaker::Props_WindStrength();
                std::memcpy(&key.propsWindBits, &propsWind, sizeof(key.propsWindBits));
                key.targetRebuildGen = g_TargetRebuildGeneration.load(std::memory_order_acquire);

                canReuse = m_HaveLiveWorldRefKey
                    && m_LiveWorldRefToken != 0
                    && g_LiveWorldRefStoredToken.load(std::memory_order_acquire) == m_LiveWorldRefToken
                    && key == m_LastLiveWorldRefKey;
            }
            if (canReuse) {
                m_LiveWorldRefPending = false;
                m_LiveWorldRefReused = true;
            } else {
                m_LiveWorldRefPending = true;
                m_LiveWorldRefReused = false;
                ++m_LiveWorldRefToken;
                if (m_LiveWorldRefToken == 0) ++m_LiveWorldRefToken;
                if (pauseCacheEligible) {
                    m_LastLiveWorldRefKey = key;
                    m_HaveLiveWorldRefKey = true;
                } else {
                    m_HaveLiveWorldRefKey = false;
                }
            }
        }

        if (recording) {
            if (m_AutoForceFullReSmoke) {
                if (!m_Restore_smoke_volume_lod_ratio_change) {
                    m_Old_smoke_volume_lod_ratio_change = Update_smoke_volume_lod_ratio_change(0.0f);
                    if (m_Old_smoke_volume_lod_ratio_change != 0.0f) m_Restore_smoke_volume_lod_ratio_change = true;
                }
                if (!m_Restore_r_csgo_mboit_force_mixed_resolution) {
                    m_Old_r_csgo_mboit_force_mixed_resolution = Update_r_csgo_mboit_force_mixed_resolution(false);
                    if (m_Old_r_csgo_mboit_force_mixed_resolution != false) m_Restore_r_csgo_mboit_force_mixed_resolution = true;
                }
            }
        }
        else {
            m_AutoForceFullReSmoke = false;
            if (m_Restore_smoke_volume_lod_ratio_change) {
                m_Restore_smoke_volume_lod_ratio_change = false;
                Update_smoke_volume_lod_ratio_change(m_Old_smoke_volume_lod_ratio_change);
            }
            if (m_Restore_r_csgo_mboit_force_mixed_resolution) {
                m_Restore_r_csgo_mboit_force_mixed_resolution = false;
                Update_r_csgo_mboit_force_mixed_resolution(m_Old_r_csgo_mboit_force_mixed_resolution);
            }
        }
    }

    bool EngineThread_HasNextRenderPass() {
        return m_RecordingExtraPassesIterator != m_RecordingExtraPasses.end()
            || m_LiveWorldRefPending;
    }

    void EngineThread_BeginNextRenderPass() {
        ++m_ExtraPassGroupCounter;
        g_RenderCommands.EngineThread_GetCommands().PassOrdinal = m_ExtraPassGroupCounter;
        auto & commands = g_RenderCommands.EngineThread_GetCommands();
        // Every plate of a frame is seen through the lens the Main render focused.
        commands.HoldLensFocus = true;
        if (m_LiveWorldRefPending && m_RecordingExtraPassesIterator == m_RecordingExtraPasses.end()) {
            // The live Players Only / Effect Nodes view's World Only reference (never shown: present suppressed).
            // Cleared here, not when the render ends, so no third render follows it: this one is the
            // frame's last and the engine's own Present (suppressed) closes it.
            m_LiveWorldRefPending = false;
            m_LiveWorldRefActive = true;
            BeginPassRender((int)Filmmaker::RenderKey::WorldOnly);
            EngineThread_Suppress_Present();
            commands.SkipLens = true;
            const uint64_t refToken = m_LiveWorldRefToken;
            commands.BeforeUi.Push([refToken](ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture){
                const AfxRenderPass::WorldReferenceView refView = AfxWorldReferenceView();
                if (refView.valid && AfxRenderPass::StoreWorldReference(pDeviceContext, g_pCurrentDepthStencilView, refView))
                    g_LiveWorldRefStoredToken.store(refToken, std::memory_order_release);
            });
            return;
        }
        if (m_RecordingExtraPassesIterator != m_RecordingExtraPasses.end())
            BeginPassRender(m_RecordingExtraPassesIterator->GetSettings().PassRenderKey());
        bool recordsAsDrawn = false, composes = false;
        auto it = m_RecordingExtraPassesIterator;
        while(it != m_RecordingExtraPasses.end()) {
            it->EngineThread_BeginFrame();
            if (it->GetSettings().IsComposedPass()) composes = true;
            else recordsAsDrawn = true;

            auto last_it = it;
            it++;
            if(it == m_RecordingExtraPasses.end()) break; // done.
            if(last_it->CompareRenderPass(*it) != 0) break; // done for this render pass.
        }
        // The lens is for the plates recorded as drawn. A render that only feeds the compositor
        // (Players only, Gun only, World only depth) gets none; one that feeds both keeps a copy
        // from before the lens for the compositor.
        commands.SkipLens = !recordsAsDrawn;
        commands.KeepCleanColor = recordsAsDrawn && composes;
    }

    void EngineThread_EndNextRenderPass() {
        if (m_LiveWorldRefActive) {
            m_LiveWorldRefActive = false;
            EndPassRender();
            return;
        }
        // End in reverse begin order: each stream restores the cvars its begin saw, so the first
        // stream (which saved the user's values) has to restore last.
        std::vector<const CStream *> group;
        while(m_RecordingExtraPassesIterator != m_RecordingExtraPasses.end()) {
            group.push_back(&*m_RecordingExtraPassesIterator);

            auto last_it = m_RecordingExtraPassesIterator;
            m_RecordingExtraPassesIterator++;
            if(m_RecordingExtraPassesIterator == m_RecordingExtraPasses.end()) break; // done.
            if(last_it->CompareRenderPass(*m_RecordingExtraPassesIterator) != 0) break; // done for this render pass.
        }
        for(auto it = group.rbegin(); it != group.rend(); it++) (*it)->EngineThread_EndFrame();

        EndPassRender();
        EngineThread_Suppress_Present();
    }

    void EngineThread_BeginMainRenderPass() {
        const bool recording = m_Recording.load(std::memory_order_relaxed);
        m_ExtraPassGroupCounter = 0;
        auto & mainCommands = g_RenderCommands.EngineThread_GetCommands();
        mainCommands.PassOrdinal = 0;
        mainCommands.HoldWorldRefAge = m_LiveWorldRefReused;
        // The Main render is always the full scene: state it (see BeginPassRender).
        if (recording) BeginPassRender((int)Filmmaker::RenderKey::Main);
        // The live World Only reference renders over the back buffer after Main, so Main has to be
        // shown before it. Queued here, while this is still Main's own command object: once the
        // render is submitted the engine thread holds the next pass's. Queued there, the reference
        // was the frame on screen, and everything drawn on Main only (the Effect Nodes) was lost.
        if (m_LiveWorldRefPending) {
            mainCommands.BeforePresent.Push([](ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture){
                AfxSceneToBackBuffer(pDeviceContext, pTexture);
            });
            EngineThread_Expect_Present();
        }
        // The Gun only reference and the Main render's Depth / Normal passes are built from the
        // scene before the lens; the Beauty plate keeps it.
        if (recording)
            mainCommands.KeepCleanColor = m_PassMainComposes || m_PassNeedsMainReference;
        if (recording && m_PassNeedsMainReference) {
            // Gun Only passes are the difference between this Main render and the NoGun render of
            // the SAME frame: keep Main's colour and depth before the extra renders overwrite them.
            mainCommands.BeforeUi.Push([](ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture){
                AfxRenderPass::StoreReference(pDeviceContext, AfxRenderPass::CleanColor(pTexture), g_pCurrentDepthStencilView);
            });
        }
        for(auto it = m_RecordingMainPass.begin(); it != m_RecordingMainPass.end(); it++) {
            it->EngineThread_BeginFrame();
        }

        if(recording) {
            auto & pRenderPassCommands = g_RenderCommands.EngineThread_GetCommands();

            if(g_ActiveCapture) {
                {
                    auto & queue = pRenderPassCommands.BeforePresent;
                    CAfxCapture * capture = g_ActiveCapture;
                    queue.Push([capture](ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture){
                        capture->OnBeforeGpuPresent(pDeviceContext, pTexture, 1.0f, 0.0f);
                    }); 
                }
                {
                    auto & queue = pRenderPassCommands.AfterPresent;
                    CAfxCapture * capture = g_ActiveCapture;
                    queue.Push([capture](ID3D11DeviceContext * pDeviceContext){
                        capture->OnAfterGpuPresent(pDeviceContext);
                    }); 
                }
            }
        }
    }

    void EngineThread_EndMainRenderPass() {
        // Reverse begin order, so saved cvars unwind to the user's values (see EndNextRenderPass).
        for(auto it = m_RecordingMainPass.rbegin(); it != m_RecordingMainPass.rend(); it++) {
            it->EngineThread_EndFrame();
        }
        g_CurrentPassRenderKey.store(-1, std::memory_order_release);

        // The live World Only reference has queued its own (EngineThread_BeginMainRenderPass).
        if(!m_LiveWorldRefPending && EngineThread_HasNextRenderPass()) EngineThread_Expect_Present();
    }

    // --- Filmmaker render-job control surface (see RenderSystemDX11Hooks.h) ---

    bool GetRecordScreenEnabled() { return m_RecordScreen && m_RecordScreen->Enabled; }
    void SetRecordScreenEnabled(bool enabled) { if (m_RecordScreen) m_RecordScreen->Enabled = enabled; }

    const char * GetRecordScreenSettingsName() {
        return (m_RecordScreen && m_RecordScreen->Settings) ? m_RecordScreen->Settings->GetName() : "";
    }

    bool SetRecordScreenSettingsByName(const char * name) {
        if (!m_RecordScreen || !name) return false;
        if (advancedfx::CRecordingSettings* settings = advancedfx::CRecordingSettings::GetByName(name)) {
            settings->AddRef();
            m_RecordScreen->Settings->Release();
            m_RecordScreen->Settings = settings;
            return true;
        }
        return false;
    }

    bool HasStream(const char * name) {
        return name && m_Streams.find(name) != m_Streams.end();
    }

    bool AddNormalStream(const char * name, bool beforeUi, const char * settingsName) {
        if (!name || m_Recording.load(std::memory_order_acquire) || m_Streams.find(name) != m_Streams.end()) return false;
        advancedfx::CRecordingSettings * recSettings = settingsName
            ? advancedfx::CRecordingSettings::GetByName(settingsName)
            : advancedfx::CRecordingSettings::GetDefault();
        if (!recSettings) return false;
        CStreamSettings settings(recSettings);
        settings.Capture = beforeUi ? CStreamSettings::Capture_e::BeforeUi
                                    : CStreamSettings::Capture_e::BeforePresent;
        if (!UTF8StringToWideString(name, settings.Name)) return false;
        auto it = m_Streams.begin();
        if (it != m_Streams.end()) settings.AutoForceFullResSmoke = it->second.AutoForceFullResSmoke;
        m_Streams.emplace(name, settings);
        return true;
    }

    // One Filmmaker multipass stream (Filmmaker/Render/RenderPassPlan.h). Always captured at the
    // BeforeUi boundary of its render, which is the only point where the scene colour AND depth of
    // that render are both bound. Streams whose visible elements are Everything are taken from the
    // Main render; the rest share one extra render per render key.
    bool AddPassStream(const char * name, int passType, int passElements, const char * settingsName,
        float depthNear, float depthFar, const float keyOut[3]) {
        if (!name || m_Recording.load(std::memory_order_acquire) || m_Streams.find(name) != m_Streams.end()) return false;
        if (passType < 0 || passType >= (int)Filmmaker::PassType::Count) return false;
        if (passElements < 0 || passElements >= (int)Filmmaker::VisibleElements::Count) return false;
        advancedfx::CRecordingSettings * recSettings = settingsName
            ? advancedfx::CRecordingSettings::GetByName(settingsName)
            : advancedfx::CRecordingSettings::GetDefault();
        if (!recSettings) return false;
        CStreamSettings settings(recSettings);
        settings.Capture = CStreamSettings::Capture_e::BeforeUi;
        settings.PassType = passType;
        settings.PassElements = passElements;
        if (passElements == (int)Filmmaker::VisibleElements::WithoutEffects) {
            settings.ParticlesAction = CStreamSettings::Action::NoDraw;
            settings.ShellsAction = CStreamSettings::Action::NoDraw;
            settings.SmokeAction = CStreamSettings::Action::NoDraw;
        }
        settings.PassDepthNear = depthNear;
        settings.PassDepthFar = depthFar;
        if (keyOut) { settings.PassKeyOut[0] = keyOut[0]; settings.PassKeyOut[1] = keyOut[1]; settings.PassKeyOut[2] = keyOut[2]; }
        if (!UTF8StringToWideString(name, settings.Name)) return false;
        auto it = m_Streams.begin();
        if (it != m_Streams.end()) settings.AutoForceFullResSmoke = it->second.AutoForceFullResSmoke;
        m_Streams.emplace(name, settings);
        return true;
    }

    bool SetStreamFolder(const char * name, const char * folderUtf8) {
        if (!name || m_Recording.load(std::memory_order_acquire)) return false; // a running stream's folder is already open
        auto it = m_Streams.find(name);
        if (it == m_Streams.end()) return false;
        std::wstring folder;
        if (folderUtf8 && *folderUtf8 && !UTF8StringToWideString(folderUtf8, folder)) return false;
        it->second.Folder = folder;
        return true;
    }

    bool GetRecordTakeSubfolder() const { return m_RecordTakeSubfolder; }
    void SetRecordTakeSubfolder(bool value) { m_RecordTakeSubfolder = value; }

    bool RemoveStream(const char * name) {
        if (!name || m_Recording.load(std::memory_order_acquire)) return false; // never mutate the stream set mid-recording
        auto it = m_Streams.find(name);
        if (it == m_Streams.end()) return false;
        m_Streams.erase(it);
        return true;
    }

    // --- Filmmaker multipass: render state shared by every stream of one extra render ----------
    //
    // Engine thread, bracketing one extra render (BeginNextRenderPass .. EndNextRenderPass). The
    // extra render re-runs the client's render output on the SAME simulation state as the Main
    // render, so everything set here changes only what that render draws, never what happens.
    //   * the World Only and No Gun renders hide the first-person viewmodel during view setup;
    //   * Without Effects keeps the viewmodel and hides particles, shells and smoke in the draw filter;
    //   * World Only drops players and gear at the scene draw hook;
    //   * Players Only is the NoGun render, masked by depth against World Only (no repaint).
    // The draw-hook policies run on the render thread, so they are published through the reliable
    // Begin/End queues of this render, and primed here for the engine-thread scene update that
    // follows immediately.
    void BeginPassRender(int key) {
        m_PassRenderKey = key;
        // The one source of truth for what this render draws (see g_CurrentPassRenderKey): set
        // before its scene update, cleared after it has been waited for.
        g_CurrentPassRenderKey.store(key, std::memory_order_release);
        if (key != (int)Filmmaker::RenderKey::WorldOnly && key != (int)Filmmaker::RenderKey::NoGun) return;
        m_PassViewmodelSaved = SetBoolCvar("r_drawviewmodel", false, &m_PassViewmodelOld);
    }

    void EndPassRender() {
        // Called after the render was waited for: nothing of it is still drawing.
        if (m_PassViewmodelSaved) {
            SetBoolCvar("r_drawviewmodel", m_PassViewmodelOld, nullptr);
            m_PassViewmodelSaved = false;
        }
        m_PassRenderKey = -1;
        g_CurrentPassRenderKey.store(-1, std::memory_order_release);
    }

    // Direct convar write with the change callback, like the stream before/after commands, so the
    // value is in effect for the render that follows (a console command would be deferred).
    static bool SetBoolCvar(const char * name, bool value, bool * outOld) {
        if (!name || !SOURCESDK::CS2::g_pCVar) return false;
        SOURCESDK::CS2::ConVarHandle handle;
        if (0 == strcmp(name, "r_drawviewmodel")) {
            static SOURCESDK::CS2::ConVarHandle s_drawViewmodelHandle;
            if (!s_drawViewmodelHandle.IsValid())
                s_drawViewmodelHandle = SOURCESDK::CS2::g_pCVar->FindConVar(name, false);
            handle = s_drawViewmodelHandle;
        } else {
            handle = SOURCESDK::CS2::g_pCVar->FindConVar(name, false);
        }
        if (!handle.IsValid()) return false;
        SOURCESDK::CS2::Cvar_s * cvar = SOURCESDK::CS2::g_pCVar->GetCvar(handle.Get());
        if (!cvar || cvar->m_eVarType != SOURCESDK::CS2::EConVarType_Bool) return false;
        SOURCESDK::CS2::CVValue_t oldValue = {};
        oldValue.m_bValue = cvar->m_Value.m_bValue;
        if (outOld) *outOld = oldValue.m_bValue;
        if (cvar->m_Value.m_bValue != value) {
            cvar->m_Value.m_bValue = value;
            SOURCESDK::CS2::g_pCVar->CallChangeCallback(handle, 0, &cvar->m_Value, &oldValue);
        }
        return true;
    }

    int m_PassRenderKey = -1;
    bool m_PassViewmodelSaved = false;
    bool m_PassViewmodelOld = true;
    bool m_PassNeedsMainReference = false;
    bool m_PassMainComposes = false; // a Depth / Normal pass of Everything (CStreamSettings::IsComposedPass)
    bool m_LiveWorldRefPending = false; // engine thread, per frame (see g_LiveWorldRefWanted)
    bool m_LiveWorldRefActive = false;  // engine thread: that reference is the render in flight
    bool m_LiveWorldRefReused = false;  // engine thread: paused demo reused cached WorldOnly ref
    bool m_HaveLiveWorldRefKey = false;
    uint64_t m_LiveWorldRefToken = 0;
    LiveWorldRefKey m_LastLiveWorldRefKey{};

private:
    class CStream : public advancedfx::IRecordStreamSettings {
	public:
		CStream(CAfxStreams * streams, const CStreamSettings & settings)
			: m_Streams(streams)
            , m_Settings(settings) {

            // A reference render writes no file: no capture, no output folder.
            if (m_Settings.PassReferenceOnly) { m_Capture = nullptr; return; }

            CAfxCapture::CaptureType_e captureType;
            switch(m_Settings.CaptureType) {
            case CStreamSettings::CaptureType_e::Rgba:
                captureType = CAfxCapture::CaptureType_Rgba;
                break;
            case CStreamSettings::CaptureType_e::DepthRgb:
                captureType = m_Settings.Depth24 ? CAfxCapture::CaptureType_Depth24 : CAfxCapture::CaptureType_Rgba;
                break;
            default:
                captureType = CAfxCapture::CaptureType_Default;
            };

            auto videoStreamCreator = m_Settings.Settings->CreateOutVideoStreamCreator(
                *this,
                *this,
                m_Streams->m_OutputFpsOverride > 0.0f
                    ? m_Streams->m_OutputFpsOverride : m_Streams->m_StartHostFrameRateValue,
                ""
            );
            m_Capture = new CAfxCapture(videoStreamCreator, captureType);
            videoStreamCreator->Release();
		}

		~CStream() {
            if (!m_Capture) return;
            CAfxCapture * capture = m_Capture;
            m_Capture = nullptr;
            ScheduleCaptureRetirement(capture);
        }

        virtual bool GetStreamFolder(std::wstring& outFolder) const {
            outFolder = m_Streams->GetTakeDir();
            outFolder.append(L"\\");
            outFolder.append(m_Settings.Folder.empty() ? m_Settings.Name : m_Settings.Folder);
            return true;
        }
        
        virtual advancedfx::StreamCaptureType GetCaptureType() const {
            switch(m_Settings.CaptureType) {
            case CStreamSettings::CaptureType_e::Rgb:
                return advancedfx::StreamCaptureType::Normal;
            case CStreamSettings::CaptureType_e::Rgba:
                return advancedfx::StreamCaptureType::Normal;
            case CStreamSettings::CaptureType_e::DepthRgb:
                if(m_Settings.Depth24) {
                    if(m_Settings.DepthZip) {
                        return advancedfx::StreamCaptureType::Depth24ZIP;
                    } else {
                        return advancedfx::StreamCaptureType::Depth24;
                    }
                } else {
                    return advancedfx::StreamCaptureType::Normal;
                }
                break;
            case CStreamSettings::CaptureType_e::DepthF:
                if(m_Settings.DepthZip) {
                    return advancedfx::StreamCaptureType::DepthFZIP;
                } else {
                    return advancedfx::StreamCaptureType::DepthF;
                }                
                break;            
            }
            return advancedfx::StreamCaptureType::Invalid;
        }

        virtual  advancedfx::CGrowingBufferPoolThreadSafe * GetImageBufferPool() const {
            return &g_ImageBufferPool;
        }

        virtual bool GetFormatBmpNotTga() const {
            return m_Streams->GetFormatBmpNotTga();
        }

        void EngineThread_BeginFrame() const {
            // Setup SceneSystem policies:
            SetupSceneFilterPolicies(m_Settings);

            // Execute before commands:
            if(!m_Settings.BeforeCommands.empty())
                ExecuteCommands(m_Settings.BeforeCommands, true);

            // Setup main clear color override:
            if(m_Settings.ClearOverride) {
                float R = m_Settings.ClearOverrideColor.R;
                float G = m_Settings.ClearOverrideColor.G;
                float B = m_Settings.ClearOverrideColor.B;
                float A = m_Settings.ClearOverrideColor.A;  
                auto & renderPassCommands = g_RenderCommands.EngineThread_GetCommands();              
                renderPassCommands.BeforeClear.Push([R,G,B,A](){
                    g_ClearRenderTargetView_ClearOverride = true;
                    g_ClearRenderTargetView_ClearOverrideColor[0] = R;
                    g_ClearRenderTargetView_ClearOverrideColor[1] = G;
                    g_ClearRenderTargetView_ClearOverrideColor[2] = B;
                    g_ClearRenderTargetView_ClearOverrideColor[3] = A;
                });                
            }

            // Setup beforeUi clear and color:
            float clearColor[4];
            if(WantsClearBeforeUi(clearColor)) {
                float R = clearColor[0];
                float G = clearColor[1];
                float B = clearColor[2];
                float A = clearColor[3];  
                auto & renderPassCommands = g_RenderCommands.EngineThread_GetCommands();              
                renderPassCommands.BeforeUi2.Push([R,G,B,A](ID3D11DeviceContext * pDeviceContext, ID3D11RenderTargetView * pTarget){
                    float clearColor[4] = {R,G,B,A};
                    pDeviceContext->ClearRenderTargetView(pTarget, clearColor);
                    Filmmaker::PostPassShared::InvalidateSceneColor();
                });
            }

            // Setup capturing:

            if (m_Settings.PassReferenceOnly) {
                // World Only reference for the Players Only mask of this same logical frame.
                g_RenderCommands.EngineThread_GetCommands().BeforeUi.Push([](ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture){
                    AfxRenderPass::StoreWorldReference(pDeviceContext, g_pCurrentDepthStencilView, AfxWorldReferenceView());
                });
                return;
            }

            if(nullptr == m_Capture) return;

            auto & renderPassCommands = g_RenderCommands.EngineThread_GetCommands();
            CAfxCapture * capture = m_Capture;
            CStreamSettings::CaptureType_e captureType = m_Settings.CaptureType;
            bool depthCompositeSmoke = m_Settings.DepthCompositeSmoke;
            bool depth24 = m_Settings.Depth24;
            float depthVal = m_Settings.DepthVal;
            float depthValMax = m_Settings.DepthValMax;
            CStreamSettings::DepthChannels_e depthChannels = m_Settings.DepthChannels;
            CStreamSettings::DepthMode_e depthMode = m_Settings.DepthMode;
            {
                auto &queue = m_Settings.Capture == CStreamSettings::Capture_e::BeforeUi ? renderPassCommands.BeforeUi : renderPassCommands.BeforePresent;
                const bool playersOnlyGreen = m_Settings.PassElements == (int)Filmmaker::VisibleElements::OnlyPlayers;
                if (m_Settings.IsPass()) {
                    Filmmaker::PassConfig pass;
                    pass.type = (Filmmaker::PassType)m_Settings.PassType;
                    pass.elements = (Filmmaker::VisibleElements)m_Settings.PassElements;
                    if (!Filmmaker::PassIsDirectCapture(pass)) {
                        AfxRenderPass::ComposeParams params;
                        params.mode = m_Settings.PassType;
                        params.mask = (int)Filmmaker::PassMaskFor(pass.elements);
                        // The job renders World Only before this (RecordStart's reference stream).
                        params.worldRef = pass.elements == Filmmaker::VisibleElements::OnlyPlayers
                            || pass.elements == Filmmaker::VisibleElements::OnlySelectedPlayer;
                        float key[4];
                        Filmmaker::RenderPlayersOnlyGreen_KeyColor(key);
                        params.keyIn[0] = key[0]; params.keyIn[1] = key[1]; params.keyIn[2] = key[2];
                        params.keyIn[3] = g_PassKeyTolerance;
                        params.keyOut[0] = m_Settings.PassKeyOut[0];
                        params.keyOut[1] = m_Settings.PassKeyOut[1];
                        params.keyOut[2] = m_Settings.PassKeyOut[2];
                        params.nearUnits = m_Settings.PassDepthNear;
                        params.farUnits = m_Settings.PassDepthFar;
                        if (g_PassDepthDebug && params.mode == (int)Filmmaker::PassType::Depth) params.mode = 6;
                        queue.Push([capture, params](ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture) mutable {
                            {
                                AfxFillPassFrame(params);
                                params.keySky = AfxSkyKeyOn();
                                if (Filmmaker::MvmDebugLog_Active()) {
                                    static std::atomic<unsigned> s_projLogs{0};
                                    if (s_projLogs.fetch_add(1, std::memory_order_relaxed) < 6)
                                        Filmmaker::MvmDebugLog_LinefAlways("render.pass.compositor",
                                            "compose mode=%d mask=%d cam=(%.1f %.1f %.1f) fwd=(%.3f %.3f %.3f) reversed=%d depthRange=(%.6f %.6f) hasW2C=%d dsv=%p",
                                            params.mode, params.mask, params.camera[0], params.camera[1], params.camera[2],
                                            params.forward[0], params.forward[1], params.forward[2], params.reversedDepth ? 1 : 0,
                                            params.depthMin, params.depthMax, g_EnvironmentFrame.hasWorldToClip ? 1 : 0,
                                            (void*)g_pCurrentDepthStencilView);
                                }
                            }
                            // Built from the scene before the lens: depth of field and the flare are Beauty effects.
                            if (ID3D11Texture2D * composed = AfxRenderPass::Compose(pDeviceContext, AfxRenderPass::CleanColor(pTexture), g_pCurrentDepthStencilView, params))
                                capture->OnBeforeGpuPresent(pDeviceContext, composed, 1.0f, 0.0f);
                            else
                                capture->OnBeforeGpuPresent(pDeviceContext, pTexture, 1.0f, 0.0f); // keeps every stream the same length
                        });
                        auto & after = renderPassCommands.AfterPresent;
                        after.Push([capture](ID3D11DeviceContext * pDeviceContext){
                            capture->OnAfterGpuPresent(pDeviceContext);
                        });
                        return;
                    }
                }
                queue.Push([capture,captureType,depthCompositeSmoke,depth24,depthVal,depthValMax,depthChannels,depthMode,playersOnlyGreen](ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture){
                    if (playersOnlyGreen && Filmmaker::MvmDebugLog_Active()) {
                        static std::atomic<unsigned> s_greenCaptureEvents{0};
                        const unsigned event = s_greenCaptureEvents.fetch_add(1, std::memory_order_relaxed);
                        if (event < 8) {
                            ID3D11Resource* currentResource = nullptr;
                            if (g_pCurrentRenderTargetView) g_pCurrentRenderTargetView->GetResource(&currentResource);
                            Filmmaker::MvmDebugLog_LinefAlways("render.playersonlygreen.capture",
                                "ordinal=%d texture=%p currentScene=%p active=%d",
                                g_RenderCommands.RenderThread_PassOrdinal(), (void*)pTexture,
                                (void*)currentResource,
                                Filmmaker::RenderPlayersOnlyGreen_RenderActive() ? 1 : 0);
                            AfxPlayersOnlyGreen_ProbePixel(pDeviceContext, pTexture, "capture");
                            if (currentResource) {
                                ID3D11Texture2D* sceneTexture = nullptr;
                                if (SUCCEEDED(currentResource->QueryInterface(
                                    __uuidof(ID3D11Texture2D), (void**)&sceneTexture)) && sceneTexture) {
                                    AfxPlayersOnlyGreen_ProbePixel(pDeviceContext, sceneTexture, "scene");
                                    sceneTexture->Release();
                                }
                            }
                            if (currentResource) currentResource->Release();
                        }
                    }
                    float zNear = depthVal;
                    float zFar = depthValMax;

                    switch(captureType) {
                    case CStreamSettings::CaptureType_e::DepthRgb:
                    case CStreamSettings::CaptureType_e::DepthF: {
                        ShaderCombo_afx_depth_ps_5_0::AFXD24_e afxD24;
                        switch(depthChannels) {
                        case CStreamSettings::DepthChannels_e::SplitRgb:
                            afxD24 = ShaderCombo_afx_depth_ps_5_0::AFXD24_1;
                            break;
                        case CStreamSettings::DepthChannels_e::Dithered:
                            afxD24 = ShaderCombo_afx_depth_ps_5_0::AFXD24_3;
                            break;
                        case CStreamSettings::DepthChannels_e::Gray:
                        default:
                            afxD24 = ShaderCombo_afx_depth_ps_5_0::AFXD24_0;
                            break;
                        }

                        ShaderCombo_afx_depth_ps_5_0::AFXDEPTHMODE_e afxDepthMode;
                        switch(depthMode) {
                        case CStreamSettings::DepthMode_e::Linear:
                            afxDepthMode = ShaderCombo_afx_depth_ps_5_0::AFXDEPTHMODE_1; 
                            break;
                        case CStreamSettings::DepthMode_e::LogE:
                            afxDepthMode = ShaderCombo_afx_depth_ps_5_0::AFXDEPTHMODE_2; 
                            break;
                        case CStreamSettings::DepthMode_e::PyramidalLinear:
                            afxDepthMode = ShaderCombo_afx_depth_ps_5_0::AFXDEPTHMODE_3; 
                            break;
                        case CStreamSettings::DepthMode_e::PyramidalLogE:
                            afxDepthMode = ShaderCombo_afx_depth_ps_5_0::AFXDEPTHMODE_4; 
                            break;
                        case CStreamSettings::DepthMode_e::Inverse:
                        default:
                                afxDepthMode = ShaderCombo_afx_depth_ps_5_0::AFXDEPTHMODE_0; 
                                break;
                        }

                        g_DepthCompositor.CaptureNormalDepth(pDeviceContext, g_pCurrentDepthStencilView,
                            depthCompositeSmoke,
                            captureType == CStreamSettings::CaptureType_e::DepthF ? CDepthCompositor::DepthTextureType_R32F : CDepthCompositor::DepthTextureType_RGB,
                            afxDepthMode,
                            afxD24,
                            zNear,
                            zFar
                        );
        
                        ID3D11RenderTargetView* pRenderTargetViews[1] = {nullptr};
                        ID3D11DepthStencilView* pDepthStencilView = nullptr;
                        pDeviceContext->OMGetRenderTargets(1, &pRenderTargetViews[0], &pDepthStencilView);
        
                        ID3D11Resource* pRenderTargetViewResource = nullptr;
                        if (pRenderTargetViews[0]) pRenderTargetViews[0]->GetResource(&pRenderTargetViewResource);
        
                        if (ID3D11Texture2D* pTexture = g_DepthCompositor.GetDepthTexture(captureType == CStreamSettings::CaptureType_e::DepthF ? CDepthCompositor::DepthTextureType_R32F : CDepthCompositor::DepthTextureType_RGB)) {
                            capture->OnBeforeGpuPresent(pDeviceContext, pTexture, zFar - zNear, zNear);
                            pTexture->Release();
                        }// else capture->OnBeforeGpuPresent(pDeviceContext, nullptr);
        
                        if (pRenderTargetViewResource) pRenderTargetViewResource->Release();
        
                        if (pDepthStencilView) pDepthStencilView->Release();
                        if (pRenderTargetViews[0]) pRenderTargetViews[0]->Release();
                    } break;
                    default:
                        capture->OnBeforeGpuPresent(pDeviceContext, pTexture, zFar - zNear, zNear);
                        break;
                    }
                });
            }
            {
                auto & queue = renderPassCommands.AfterPresent;
                queue.Push([capture](ID3D11DeviceContext * pDeviceContext){
                    capture->OnAfterGpuPresent(pDeviceContext);
                }); 
            }
        }

        void EngineThread_EndFrame() const {
            // Execute after commands:
            if(!m_Settings.AfterCommands.empty())
                ExecuteCommands(m_Settings.AfterCommands);

            // Put back what the before commands changed, so a stream never leaves its cvar
            // values behind (a preset's "after X 1" would otherwise enable an X the user had off).
            RestoreSavedCvars();

            // Clear SceneSystem policies:
            ClearSceneFliterSystemPolicies();
        } 

        bool WantsClearBeforeUi(float outColor[4]) const {
            if(m_Settings.ClearBeforeUi) {
                outColor[0] = m_Settings.ClearBeforeUiColor.R;
                outColor[1] = m_Settings.ClearBeforeUiColor.G;
                outColor[2] = m_Settings.ClearBeforeUiColor.B;
                outColor[3] = m_Settings.ClearBeforeUiColor.A;
                return true;
            }
            return false;
        }

        bool CanCaptureInMainPass() const {
            return m_Settings.CanCaptureInMainPass();                
        }

        // Read access for the pass-policy schedule builder (RecordStart): the schedule needs the
        // pass-defining fields of each group head, nothing more.
        const CStreamSettings & GetSettings() const { return m_Settings; }

        int CompareRenderPass(const CStream & o) const {
            return m_Settings.CompareRenderPass(o.m_Settings);
        }

    private:
        CAfxStreams * m_Streams;
        CStreamSettings m_Settings;
        CAfxCapture * m_Capture;

        typedef decltype(SOURCESDK::CS2::g_pCVar->FindConVar("", false)) CvarHandle_t;
        struct SavedCvar {
            CvarHandle_t Handle;
            unsigned char Value[sizeof(SOURCESDK::CS2::CVValue_t)];
            bool IsString;
            std::string Text; // strings own heap memory, so they are kept as text, not raw bytes
        };
        mutable std::vector<SavedCvar> m_SavedCvars;

        void RestoreSavedCvars() const {
            for(auto it = m_SavedCvars.rbegin(); it != m_SavedCvars.rend(); it++) {
                if(SOURCESDK::CS2::Cvar_s * p_cvar = SOURCESDK::CS2::g_pCVar->GetCvar(it->Handle.Get())) {
                    SOURCESDK::CS2::CVValue_t oldValue = {};
                    if(it->IsString) {
                        oldValue.m_szValue.Set(p_cvar->m_Value.m_szValue.Get());
                        p_cvar->m_Value.m_szValue.Set(it->Text.c_str());
                    } else {
                        memcpy(&oldValue, &p_cvar->m_Value, sizeof(oldValue));
                        memcpy(&p_cvar->m_Value, it->Value, sizeof(it->Value));
                    }
                    SOURCESDK::CS2::g_pCVar->CallChangeCallback(it->Handle, 0, &p_cvar->m_Value, &oldValue);
                }
            }
            m_SavedCvars.clear();
        }

        void ExecuteCommands(const std::list<std::list<std::string>> & commands, bool saveOriginals = false) const {
            for(auto it = commands.begin(); it != commands.end(); it++) {
                auto & command = *it;
                auto it2 = command.begin();
                if(it2 == command.end()) continue;
                const char * pArg0 = it2->c_str();
                auto cvar_handle = SOURCESDK::CS2::g_pCVar->FindConVar(pArg0, false);
                if(SOURCESDK::CS2::Cvar_s * p_cvar = SOURCESDK::CS2::g_pCVar->GetCvar(cvar_handle.Get())) {
                    const char * pszError = nullptr;
                    const char * pszWrongNumberOfArguments = "Wrong number of arguments";
                    auto & value = p_cvar->m_Value;
                    if(saveOriginals) {
                        bool saved = false;
                        for(auto & s : m_SavedCvars) if(s.Handle.Get() == cvar_handle.Get()) { saved = true; break; }
                        if(!saved) {
                            SavedCvar s = { cvar_handle };
                            s.IsString = p_cvar->m_eVarType == SOURCESDK::CS2::EConVarType_String;
                            if(s.IsString) {
                                const char * text = value.m_szValue.Get();
                                s.Text = text ? text : "";
                            } else memcpy(s.Value, &value, sizeof(s.Value));
                            m_SavedCvars.push_back(s);
                        }
                    }
                    switch(p_cvar->m_eVarType) {
                    case SOURCESDK::CS2::EConVarType_Bool:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_bValue = value.m_bValue;
                            value.m_bValue = 0 == strcmp("true", it2->c_str()) || 0 != std::strtol(it2->c_str(),nullptr,10);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_Int16:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_i16Value = value.m_i16Value;                            
                            value.m_i16Value = (int16_t)std::strtol(it2->c_str(),nullptr,10);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_UInt16:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_u16Value = value.m_u16Value;                            
                            value.m_u16Value = (uint16_t)std::strtoul(it2->c_str(),nullptr,10);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_Int32:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_i32Value = value.m_i32Value;                               
                            value.m_i32Value = (int32_t)std::strtol(it2->c_str(),nullptr,10);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_UInt32:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_u32Value = value.m_u32Value;                               
                            value.m_u32Value = (uint32_t)std::strtoul(it2->c_str(),nullptr,10);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_Int64:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_i64Value = value.m_i64Value;                               
                            value.m_i64Value = (int64_t)std::strtoll(it2->c_str(),nullptr,10);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_UInt64:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_u64Value = value.m_u64Value;                               
                            value.m_u64Value = (uint64_t)std::strtoull(it2->c_str(),nullptr,10);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_Float32:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_flValue = value.m_flValue;                               
                            value.m_flValue = std::strtof(it2->c_str(),nullptr);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;                    
                    case SOURCESDK::CS2::EConVarType_Float64:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_dbValue = value.m_dbValue;                               
                            value.m_dbValue = std::strtod(it2->c_str(),nullptr);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }    
                        break;           
                    case SOURCESDK::CS2::EConVarType_String:
                        if(command.size() < 2) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++;
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_szValue.Set(value.m_szValue.Get());
                            value.m_szValue.Set(it2->c_str());
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }    
                        break;           
                    case SOURCESDK::CS2::EConVarType_Color:
                        if(command.size() < 5) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++; float f1 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f2 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f3 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f4 =std::strtof( it2->c_str(),nullptr);
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_clrValue = value.m_clrValue;
                            value.m_clrValue.SetColor(f1,f2,f3,f4);
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;                    
                    case SOURCESDK::CS2::EConVarType_Vector2:
                        if(command.size() < 3) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++; float f1 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f2 = std::strtof(it2->c_str(),nullptr);
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_vec2Value = value.m_vec2Value;
                            value.m_vec2Value.x = f1;
                            value.m_vec2Value.y = f2;
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_Vector3:
                        if(command.size() < 4) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++; float f1 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f2 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f3 = std::strtof(it2->c_str(),nullptr);
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_vec3Value = value.m_vec3Value;
                            value.m_vec3Value.x = f1;
                            value.m_vec3Value.y = f2;
                            value.m_vec3Value.z = f3;
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_Vector4:
                        if(command.size() < 5) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++; float f1 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f2 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f3 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f4 =std::strtof( it2->c_str(),nullptr);
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_vec4Value = value.m_vec4Value;
                            value.m_vec4Value.x = f1;
                            value.m_vec4Value.y = f2;
                            value.m_vec4Value.z = f3;
                            value.m_vec4Value.w = f4;
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_Qangle:
                        if(command.size() < 4) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++; float f1 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f2 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f3 = std::strtof(it2->c_str(),nullptr);
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_angValue = value.m_angValue;
                            value.m_angValue.x = f1;
                            value.m_angValue.y = f2;
                            value.m_angValue.z = f3;
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;
                    case SOURCESDK::CS2::EConVarType_VectorWS:
                        if(command.size() < 4) pszError = pszWrongNumberOfArguments;
                        else  {
                            it2++; float f1 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f2 = std::strtof(it2->c_str(),nullptr);
                            it2++; float f3 = std::strtof(it2->c_str(),nullptr);
                            SOURCESDK::CS2::CVValue_t oldValue = {};
                            oldValue.m_vecwsValue = value.m_vecwsValue;
                            value.m_vecwsValue.x = f1;
                            value.m_vecwsValue.y = f2;
                            value.m_vecwsValue.z = f3;
                            SOURCESDK::CS2::g_pCVar->CallChangeCallback(cvar_handle, 0, &value, &oldValue);
                        }
                        break;                        
                    default:
                        pszError = "Unknown cvar type";
                        break;
                    }
                    if(pszError){
                        advancedfx::Warning("AFXWARNING: \"%s\" cvar to be set has the following problem: %s.", pArg0,pszError);
                    }
                } else {
                   SOURCESDK::CS2::ConCommandHandle cmd_handle = SOURCESDK::CS2::g_pCVar->FindCommand(pArg0, false );
                    if(cmd_handle.IsValid()) {
                        std::vector<const char *> vecArgs(command.size());
                        size_t i = 0;
                        while(it2 != command.end()) {
                            vecArgs[i] = it2->c_str();
                            it2++;
                            i++;
                        }
                        SOURCESDK::CS2::g_pCVar->DispatchConCommand(cmd_handle, SOURCESDK::CS2::CCommandContext(SOURCESDK::CS2::CT_FIRST_SPLITSCREEN_CLIENT,0), SOURCESDK::CS2::CCommand(vecArgs.size(),vecArgs.data()));
                    } else {
                        advancedfx::Warning("AFXWARNING: \"%s\" to be set / executed is not a command or cvar.", pArg0);
                    }
                }
            }
        }
	};

    struct RenderPassCompare {
          bool operator() (const CStream & lhs, const CStream & rhs) const {
            return lhs.CompareRenderPass(rhs) < 0;
        }
    };

    std::list<CStream> m_RecordingMainPass;
    std::multiset<CStream,RenderPassCompare> m_RecordingExtraPasses;
    std::multiset<CStream,RenderPassCompare>::iterator m_RecordingExtraPassesIterator;
    // Distinct extra-pass groups begun this capture frame; ordinal = 1 + index. Reset when the
    // main pass begins, so a frame with fewer groups can never inherit a stale count.
    int m_ExtraPassGroupCounter = 0;

    std::map<std::string, CStreamSettings> m_Streams;

    bool m_Shutdown = false;
    advancedfx::StreamCaptureType m_StreamCaptureType = advancedfx::StreamCaptureType::Normal;
    bool m_FormatBmpAndNotTga = false;
    bool m_StartMovieWav = true;
    bool m_OverrideFps = false;
    float m_OverrideFpsValue = 60.0;
    std::string m_RecordName = "untitled_rec";
    std::atomic<bool> m_RecordingCapturesAfterUi{false};
    
	class CRecordScreen {
	public:
		bool Enabled;
		advancedfx::CRecordingSettings* Settings;

		CRecordScreen(bool enabled, advancedfx::CRecordingSettings* settings)
			: Enabled(enabled)
			, Settings(settings)
		{
			settings->AddRef();
		}

		CRecordScreen(const CRecordScreen& other)
		: Enabled(other.Enabled)
		, Settings(other.Settings) {
			Settings->AddRef();
		}

		~CRecordScreen() {
			Settings->Release();
		}
	};
	CRecordScreen* m_RecordScreen;

    std::atomic<bool> m_Recording{false};
    bool m_RecordTakeSubfolder = true; // see AfxStreams_SetRecordTakeSubfolder
	std::atomic<int> m_RecordedSourceFrameCount{0};
    std::wstring m_TakeDir;
    bool m_StartMovieWavUsed = false;
    float m_StartHostFrameRateValue = 60.0;
    // Output/mux framerate override for stream creators (0 = use m_StartHostFrameRateValue).
    // The Filmmaker render job sets this to the PLAYBACK fps: under the timescale dial the
    // recorder samples at fps/timescale (host_framerate lock), but the encoded file must play
    // at the output fps or the slow motion collapses back to real time in the container.
    float m_OutputFpsOverride = 0.0f;
    
    bool m_UsedHostFramerRateValue = false;
    float m_OldValue_host_framerate;
    bool m_OldValue_r_always_render_all_windows;
    int m_OldValue_engine_no_focus_sleep;
    bool m_OldValue_r_wait_on_present;

    bool m_AutoForceFullReSmoke = false;

    bool m_CompositeSmoke = false;

    bool m_Restore_smoke_volume_lod_ratio_change = false;
    float m_Old_smoke_volume_lod_ratio_change = 0.6;

    bool m_Restore_r_csgo_mboit_force_mixed_resolution = false;
    bool m_Old_r_csgo_mboit_force_mixed_resolution = false;

    bool Console_CheckStreamName(char const * value)
    {
        if(StringIsEmpty(value))
        {
            advancedfx::Warning("AFXERROR: Stream name can not be empty.\n");
            return false;
        }
        if(!StringIsAlNum(value))
        {
            advancedfx::Warning("AFXERROR: Stream name must be alphanumeric.\n");
            return false;
        }

        // Check if name is unique:
        if(m_Streams.find(value) != m_Streams.end())
        {
            advancedfx::Warning("AFXERROR: Stream name must be unique, \"%s\" is already in use.\n", value);
            return false;
        }

        return true;
    }

    void EngineThread_Suppress_Present() {
        auto & pRenderPassCommands = g_RenderCommands.EngineThread_GetCommands();
        {
            auto & queue = pRenderPassCommands.BeforePresent;
            CAfxCapture * capture = g_ActiveCapture;
            queue.Push([capture](ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture){
                g_Present_Suppress = true;
            }); 
        }
        {
            auto & queue = pRenderPassCommands.AfterPresent;
            CAfxCapture * capture = g_ActiveCapture;
            queue.Push([capture](ID3D11DeviceContext * pDeviceContext){
                g_Present_Suppress = false;
            }); 
        }
    }

    void EngineThread_Expect_Present() {
        auto & pRenderPassCommands = g_RenderCommands.EngineThread_GetCommands();
        {
            auto & queue = pRenderPassCommands.BeforePresent;
            CAfxCapture * capture = g_ActiveCapture;
            queue.Push([capture](ID3D11DeviceContext * pDeviceContext, ID3D11Texture2D * pTexture){
                g_bExpectPresent = true;
            }); 
        }
        {
            auto & queue = pRenderPassCommands.AfterPresent;
            CAfxCapture * capture = g_ActiveCapture;
            queue.Push([capture](ID3D11DeviceContext * pDeviceContext){
                g_bExpectPresent = false;
            }); 
        }        
    }
} g_AfxStreams;

void AfxStreams_ShutDown() {
    g_AfxStreams.ShutDown();
}

bool AfxStreams_HasPendingCaptureFinalization() {
    return g_PendingCaptureRetirements.load(std::memory_order_acquire) > 0;
}

bool g_bEngine_Prepared = false;

bool __fastcall New_CRenderDeviceBase_Present(
    void * This, void * Rdx, void * R8d, void * R9d, void * Stack0, void * Stack1, void * Stack2, void * Stack3, void * Stack4) {

    bool result = g_Old_CRenderDeviceBase_Present(This, Rdx, R8d, R9d, Stack0, Stack1, Stack2, Stack3, Stack4);

    g_bEngine_Prepared = false;

    return result;
}

void CAfxStreams::Console_RecordScreen(advancedfx::ICommandArgs* args) {
	int argC = args->ArgC();
	char const* arg0 = args->ArgV(0);

	if (2 <= argC)
	{
		char const* arg1 = args->ArgV(1);
		if (0 == _stricmp(arg1, "enabled")) {
			if (3 <= argC) {
				m_RecordScreen->Enabled = 0 != atoi(args->ArgV(2));
				return;
			}

			advancedfx::Message(
				"%s enabled 0|1 - Disable (0, default) or enable (1) game screen recording.\n"
				"Current value: %i\n"
				, arg0
				, (m_RecordScreen->Enabled?1:0)
			);
			return;
		}
		if (0 == _stricmp(arg1, "settings")) {
			if (3 <= argC)
			{
				char const* arg2 = args->ArgV(2);

				if (advancedfx::CRecordingSettings* settings = advancedfx::CRecordingSettings::GetByName(arg2))
				{
					settings->AddRef();
					m_RecordScreen->Settings->Release();
					m_RecordScreen->Settings = settings;
				}
				else
				{
					advancedfx::Warning("AFXERROR: There is no recording setting named %s\n", arg2);
				}

				return;
			}

			advancedfx::Message(
				"%s settings <name> - Set recording settings to use from mirv_streams settings.\n"
				"Current value: %s\n"
				, arg0
				, m_RecordScreen->Settings->GetName()
			);

			return;
		}
	}

	advancedfx::Message(
		"%s enabled [...] - Enables / disables screen recording.\n"
		"%s settings [...] - Controls recording settings.\n"
		, arg0
		, arg0
	);
}

void CAfxStreams::Console_Add(advancedfx::ICommandArgs* args) {
	int argC = args->ArgC();
	char const* arg0 = args->ArgV(0);

	if (3 <= argC)
	{
        char const* arg1 = args->ArgV(1);
        char const* arg2 = args->ArgV(2);

        CStreamSettings settings(advancedfx::CRecordingSettings::GetDefault());

        if(0 == _stricmp(arg1,"normal")) {
        } else if(0 == _stricmp(arg1,"hudBlack")) {
            settings.ClearBeforeUiColor.R = 0.0f;
            settings.ClearBeforeUiColor.G = 0.0f;
            settings.ClearBeforeUiColor.B = 0.0f;
            settings.ClearBeforeUiColor.A = 0.0f;
            settings.ClearBeforeUi = true;
        } else if(0 == _stricmp(arg1,"hudWhite")) {
            settings.ClearBeforeUiColor.R = 1.0f;
            settings.ClearBeforeUiColor.G = 1.0f;
            settings.ClearBeforeUiColor.B = 1.0f;
            settings.ClearBeforeUiColor.A = 0.0f;
            settings.ClearBeforeUi = true;
        } else if(0 == _stricmp(arg1,"depth")) {
            settings.Capture = CStreamSettings::Capture_e::BeforeUi;
            settings.CaptureType = CStreamSettings::CaptureType_e::DepthRgb;
            // Suggested defaults by Riki:
            settings.DepthVal = 4096;
            settings.DepthValMax = 0;
            settings.DepthChannels = CStreamSettings::DepthChannels_e::Dithered;
            settings.DepthMode = CStreamSettings::DepthMode_e::PyramidalLinear;
        } else if(0 == _stricmp(arg1,"world")) {
            settings.Capture = CStreamSettings::Capture_e::BeforeUi;
            settings.ViewModelAction = CStreamSettings::Action::NoDraw;
            settings.ParticlesAction = CStreamSettings::Action::NoDraw;
            settings.FirstPersonLegsAction = CStreamSettings::Action::NoDraw;
            settings.ShellsAction = CStreamSettings::Action::NoDraw;
            settings.WeaponsAction = CStreamSettings::Action::NoDraw;
            settings.PlayersAction = CStreamSettings::Action::NoDraw;
            settings.SmokeAction = CStreamSettings::Action::NoDraw;
            settings.OverlaysAction = CStreamSettings::Action::NoDraw;          
        } else if(0 == _stricmp(arg1,"playersMatte")) {
            settings.Capture = CStreamSettings::Capture_e::BeforeUi;
            settings.CaptureType = CStreamSettings::CaptureType_e::Rgba;
            settings.ViewModelAction = CStreamSettings::Action::NoDraw;
            settings.ParticlesAction = CStreamSettings::Action::NoDraw;
            settings.ShellsAction = CStreamSettings::Action::ZOnly;
            settings.WeaponsAction = CStreamSettings::Action::ZOnly;
            settings.WorldAction = CStreamSettings::Action::ZOnly;
            settings.SkyAction = CStreamSettings::Action::ZOnly;
            settings.SmokeAction = CStreamSettings::Action::NoDraw;
            settings.OverlaysAction = CStreamSettings::Action::NoDraw;
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
        } else if(0 == _stricmp(arg1,"weaponsMatte")) {
            settings.Capture = CStreamSettings::Capture_e::BeforeUi;
            settings.CaptureType = CStreamSettings::CaptureType_e::Rgba;
            settings.ViewModelAction = CStreamSettings::Action::NoDraw;
            settings.ParticlesAction = CStreamSettings::Action::NoDraw;
            settings.FirstPersonLegsAction = CStreamSettings::Action::NoDraw;
            settings.ShellsAction = CStreamSettings::Action::ZOnly;
            settings.PlayersAction = CStreamSettings::Action::ZOnly;
            settings.WorldAction = CStreamSettings::Action::ZOnly;
            settings.SkyAction = CStreamSettings::Action::ZOnly;
            settings.SmokeAction = CStreamSettings::Action::NoDraw;
            settings.OverlaysAction = CStreamSettings::Action::NoDraw;
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
        } else if(0 == _stricmp(arg1,"viewModelMatte")) {
            settings.Capture = CStreamSettings::Capture_e::BeforeUi;
            settings.CaptureType = CStreamSettings::CaptureType_e::Rgba;
            settings.ParticlesAction = CStreamSettings::Action::NoDraw;
            settings.FirstPersonLegsAction = CStreamSettings::Action::NoDraw;
            settings.WeaponsAction = CStreamSettings::Action::NoDraw;
            settings.PlayersAction = CStreamSettings::Action::NoDraw;
            settings.WorldAction = CStreamSettings::Action::NoDraw;
            settings.SkyAction = CStreamSettings::Action::NoDraw;
            settings.SmokeAction = CStreamSettings::Action::NoDraw;
            settings.OverlaysAction = CStreamSettings::Action::NoDraw;
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
        } else if(0 == _stricmp(arg1,"particlesBlack")) {
            settings.ClearOverrideColor.R = 0.0f;
            settings.ClearOverrideColor.G = 0.0f;
            settings.ClearOverrideColor.B = 0.0f;
            settings.ClearOverrideColor.A = 1.0f;
            settings.ClearOverride = true;
            settings.Capture = CStreamSettings::Capture_e::BeforeUi;
            settings.CaptureType = CStreamSettings::CaptureType_e::Rgba;
            settings.ViewModelAction = CStreamSettings::Action::ZOnly;
            settings.FirstPersonLegsAction = CStreamSettings::Action::ZOnly;
            settings.ShellsAction = CStreamSettings::Action::ZOnly;
            settings.WeaponsAction = CStreamSettings::Action::ZOnly;
            settings.PlayersAction = CStreamSettings::Action::ZOnly;
            settings.WorldAction = CStreamSettings::Action::ZOnly;
            settings.SkyAction = CStreamSettings::Action::ZOnly;
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
        } else if(0 == _stricmp(arg1,"particlesWhite")) {
            settings.ClearOverrideColor.R = 1.0f;
            settings.ClearOverrideColor.G = 1.0f;
            settings.ClearOverrideColor.B = 1.0f;
            settings.ClearOverrideColor.A = 1.0f;
            settings.ClearOverride = true;
            settings.Capture = CStreamSettings::Capture_e::BeforeUi;
            settings.CaptureType = CStreamSettings::CaptureType_e::Rgba;
            settings.ViewModelAction = CStreamSettings::Action::ZOnly;
            settings.FirstPersonLegsAction = CStreamSettings::Action::ZOnly;
            settings.ShellsAction = CStreamSettings::Action::ZOnly;
            settings.WeaponsAction = CStreamSettings::Action::ZOnly;
            settings.PlayersAction = CStreamSettings::Action::ZOnly;
            settings.WorldAction = CStreamSettings::Action::ZOnly;
            settings.SkyAction = CStreamSettings::Action::ZOnly;
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("0");
                settings.BeforeCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_overlays");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
            {
                std::list<std::string> command;
                command.emplace_back("r_csgo_render_decals");
                command.emplace_back("1");
                settings.AfterCommands.emplace_back(command);
            }
        } else {
            advancedfx::Warning("AFXERROR: \"%s\" is not a valid stream template.\n", arg1);
            return;
        }
        
        if(!Console_CheckStreamName(arg2)) return;

        if (!UTF8StringToWideString(arg2, settings.Name))
        {
            advancedfx::Warning("AFXERROR: Could not convert \"%s\" from UTF8 to wide string.\n", arg2);
            return;
        }

        auto it = m_Streams.begin();
        if(it != m_Streams.end()) {
            // Copy globally shared settings from first stream:
            settings.AutoForceFullResSmoke = it->second.AutoForceFullResSmoke;
        }

        m_Streams.emplace(arg2, settings);
        return;
	}

	advancedfx::Message(
		"%s normal|depth|hudBlack|hudWhite|world|playersMatte|weaponsMatte|viewModelMatte|particlesBlack|particlesWhite <sUniqueStreamName> - Adds a stream of given type.\n"
		, arg0
	);
}

void CAfxStreams::Console_Edit_RenderCommands(std::list<std::list<std::string>> & commands, advancedfx::ICommandArgs* args) {
 	int argC = args->ArgC();
	char const* arg0 = args->ArgV(0);
    
    if(2 <= argC) {
        char const* arg1 = args->ArgV(1);
        if(0 == strcmp("add", arg1))
        {
            if(3 <= argC) {
                std::list<std::string> command;
                for(int i = 2; i < argC; i++) {
                    command.emplace_back(args->ArgV(i));
                }
                commands.emplace_back(command);
                return;
            }
            advancedfx::Message(
                "%s add <sCommandOrCvar> (<sArgument>)*\n"
                , arg0
            );
            return;
        }
        else if(0 == strcmp("print",arg1)) {
            int index = 0;
            for(auto it = commands.begin(); it != commands.end(); it++){
                auto & command = *it;
                advancedfx::Message("%i:", index);
                for(auto it2 = command.begin(); it2 != command.end(); it2++){
                    advancedfx::Message(" \"%s\"", it2->c_str());                    
                }
                advancedfx::Message("\n");
                index++;
            }
            return;
        }
        else if(0 == strcmp("clear",arg1)) {
            commands.clear();
            return;
        }
    }
    
	advancedfx::Message(
		"%s add [...] - Adds a command with arguments to the list.\n"
		"%s print - Prints the command list.\n"
		"%s clear - Clears the command list.\n"
		, arg0
		, arg0
		, arg0
	);
}

namespace {

// Console vocabulary for the two Source 2 pass levers that stand in for Source 1's baseFx material
// actions. CStreamSettings deliberately stores both as plain ints so the generic recorder settings
// do not have to include the SceneSystem / material-override headers; the mapping lives here, next
// to the only code that has to name them.
struct CTokenValue { const char* token; int value; };


} // namespace
const char * StreamSettingsActionToString(CStreamSettings::Action value) {
    switch(value) {
    case CStreamSettings::Action::Draw:
        return "draw";
    case CStreamSettings::Action::NoDraw:
        return "noDraw";
    case CStreamSettings::Action::ZOnly:
        return "zOnly";
    }
    return "(unknown)";
}

bool AssignStreamSettingsAction(CStreamSettings::Action &action, const char * value) {
    if(0 == _stricmp(value,"draw")) {
        action = CStreamSettings::Action::Draw;
        return true;
    }
    if(0 == _stricmp(value,"noDraw")) {
        action = CStreamSettings::Action::NoDraw;
        return true;
    }
    if(0 == _stricmp(value,"zOnly")) {
        action = CStreamSettings::Action::ZOnly;
        return true;
    }
    return false;
}

void StreamSettingsActionSubCommand(CStreamSettings::Action &action, advancedfx::ICommandArgs * args) {
    int argC = args->ArgC();
    const char * cmd0 = args->ArgV(0);
    
    if(2 <= argC) {
        const char * cmd1 = args->ArgV(1);
        if(AssignStreamSettingsAction(action, cmd1))
            return;
    }
    
    advancedfx::Message(
        "%s draw|noDraw|zOnly\n"
        "Current value: %s\n"
        , cmd0, StreamSettingsActionToString(action));    
}

void CAfxStreams::Console_Edit(advancedfx::ICommandArgs* args) {
	int argC = args->ArgC();
	char const* arg0 = args->ArgV(0);

    if(2 <= argC) {
        char const* arg1 = args->ArgV(1);

        auto it = m_Streams.find(arg1);

        if(it == m_Streams.end()) {
            advancedfx::Warning("AFXERROR: No stream named \"%s\" exists.\n", arg1);
            return;            
        }

        auto &stream = it->second;

        if(3 <= argC) {
            char const* arg2 = args->ArgV(2);

            if(0 == _stricmp("record", arg2)) {
                if(4 <= argC) {
                    stream.Record = 0 != atoi(args->ArgV(3));
                    return;
                }

                advancedfx::Message(
                    "%s %s record 0|1 - Whether to record (1) or not (0).\n"
                    "Current value: %i\n"
                    , arg0, arg1
                    , stream.Record ? 1 : 0
                );
                return;
            } else if(0 == _stricmp("capture", arg2)) {
                if(4 <= argC) {
                    char const* arg3 = args->ArgV(3);

                    if(0 == _stricmp("beforePresent", arg3)) {
                        stream.Capture = CStreamSettings::Capture_e::BeforePresent;
                        return;
                    } else if(0 == _stricmp("beforeUI", arg3)) {
                        stream.Capture = CStreamSettings::Capture_e::BeforeUi;
                        return;
                    }
                }

                const char * currentValue = "[unknown]";
                switch(stream.Capture) {
                case CStreamSettings::Capture_e::BeforePresent:
                    currentValue ="beforePresent";
                    break;
                    case CStreamSettings::Capture_e::BeforeUi:
                    currentValue ="beforeUi";
                    break;
                }

                advancedfx::Message(
                    "%s %s capture beforePresent|beforeUi\n"
                    "\tbeforePresent - Capture the game presents on screen.\n"
                    "\tbeforeUi - Capture before Panorama UI is drawn.\n"
                    "Current value: %s\n"
                    , arg0, arg1
                    , currentValue
                ); 
                return;                 
            } else if (0 == _stricmp("settings", arg2)) {
                if (4 <= argC)
                {
                    char const* arg3 = args->ArgV(3);
    
                    if (advancedfx::CRecordingSettings* settings = advancedfx::CRecordingSettings::GetByName(arg3))
                    {
                        settings->AddRef();
                        stream.Settings->Release();
                        stream.Settings = settings;
                    }
                    else
                    {
                        advancedfx::Warning("AFXERROR: There is no recording setting named %s\n", arg3);
                    }
    
                    return;
                }
    
                advancedfx::Message(
                    "%s settings <name> - Set recording settings to use from mirv_streams settings.\n"
                    "Current value: %s\n"
                    , arg0
                    , stream.Settings->GetName()
                );
    
                return;
            } else if(0 == _stricmp("captureType", arg2)) {
                if(4 <= argC) {
                    char const* arg3 = args->ArgV(3);

                    if(0 == _stricmp("rgb", arg3)) {
                        stream.CaptureType = CStreamSettings::CaptureType_e::Rgb;
                        return;
                    } else if(0 == _stricmp("rgba", arg3)) {
                        stream.CaptureType = CStreamSettings::CaptureType_e::Rgba;
                        return;
                    } else if(0 == _stricmp("depthRgb", arg3)) {
                        stream.CaptureType = CStreamSettings::CaptureType_e::DepthRgb;
                        stream.Depth24 = false;
                        return;
                    } else if(0 == _stricmp("depth24", arg3)) {
                        stream.CaptureType = CStreamSettings::CaptureType_e::DepthRgb;
                        stream.Depth24 = true;
                        stream.DepthZip = false;
                        return;
                    } else if(0 == _stricmp("depth24ZIP", arg3)) {
                        // Was advertised by the help text and printable as a current value, but had
                        // no parse branch: the command silently fell through to printing help.
                        stream.CaptureType = CStreamSettings::CaptureType_e::DepthRgb;
                        stream.Depth24 = true;
                        stream.DepthZip = true;
                        return;
                    } else if(0 == _stricmp("depthF", arg3)) {
                        stream.CaptureType = CStreamSettings::CaptureType_e::DepthF;
                        stream.DepthZip = false;
                        return;
                    } else if(0 == _stricmp("depthFZIP", arg3)) {
                        stream.CaptureType = CStreamSettings::CaptureType_e::DepthF;
                        stream.DepthZip = true;
                        return;
                    }
                }

                const char * currentValue = "[unknown]";
                switch(stream.CaptureType) {
                case CStreamSettings::CaptureType_e::Rgb:
                    currentValue ="rgb";
                    break;
                case CStreamSettings::CaptureType_e::Rgba:
                    currentValue ="rgba";
                    break;
                case CStreamSettings::CaptureType_e::DepthRgb:
                    if(stream.Depth24) {
                        if(stream.DepthZip) {
                            currentValue = "depth24ZIP";
                        } else {
                            currentValue = "depth24";
                        }
                    } else {
                        currentValue = "depthRgb";
                    }
                    break;
                case CStreamSettings::CaptureType_e::DepthF:
                    if(stream.DepthZip) {
                        currentValue = "depthFZIP";
                    } else {
                        currentValue = "depthF";
                    }                
                    break;
                }

                advancedfx::Message(
                    "%s %s captureType rgb|rgba|depthRgb|depth24|depth24ZIP|depthF|depthFZIP\n"
                    "\trgb - 3 channels (RGB).\n"
                    "\trgba - 4 channels (RGBA).\n"
                    "\tdepthRgb - Capture depth with 3 channels (RGB).\n"
                    "\tdepth24 - Capture depth with 3 channels (RGB) and tansform to OpenEXR depth (not recommended).\n"
                    "\tdepth24ZIP - Capture depth with 3 channels (RGB) and tansform to compressed OpenEXR depth (not recommended).\n"
                    "\tdepthF - Capture depth with 1 channel to OpenEXR depth.\n"
                    "\tdepthFZIP - Capture depth with 1 channel to compressed OpenEXR depth.\n"
                    "Current value: %s\n"
                    , arg0, arg1
                    , currentValue
                ); 
                return;            
            } else if(0 == _stricmp("depthCompositeSmoke", arg2)) {
                if(4 <= argC) {
                    stream.DepthCompositeSmoke = 0 != atoi(args->ArgV(3));
                    return;
                }

                advancedfx::Message(
                    "%s %s depthCompositeSmoke 0|1 - Whether to composite smoke depth (1) or not (0).\n"
                    "Current value: %i\n"
                    , arg0, arg1
                    , stream.DepthCompositeSmoke ? 1 : 0
                );
                return;
            } else if(0 == _stricmp("depthVal", arg2)) {
                if(4 <= argC) {
                    stream.DepthVal = atof(args->ArgV(3));
                    return;
                }

                advancedfx::Message(
                    "%s %s depthVal <fValue>\n"
                    "Current value: %f\n"
                    , arg0, arg1
                    , stream.DepthVal
                );
                return;
            } else if(0 == _stricmp("depthValMax", arg2)) {
                if(4 <= argC) {
                    stream.DepthValMax = atof(args->ArgV(3));
                    return;
                }

                advancedfx::Message(
                    "%s %s depthValMax <fValue>\n"
                    "Current value: %f\n"
                    , arg0, arg1
                    , stream.DepthValMax
                );
                return;
            } else if(0 == _stricmp("depthChannels", arg2)) {
                if(4 <= argC) {
                    char const* arg3 = args->ArgV(3);

                    if(0 == _stricmp("gray", arg3)) {
                        stream.DepthChannels = CStreamSettings::DepthChannels_e::Gray;
                        return;
                    } else if(0 == _stricmp("splitRgb", arg3)) {
                        stream.DepthChannels = CStreamSettings::DepthChannels_e::SplitRgb;
                        return;
                    } else if(0 == _stricmp("dithered", arg3)) {
                        stream.DepthChannels = CStreamSettings::DepthChannels_e::Dithered;
                        return;
                    }
                }

                const char * currentValue = "[unknown]";
                switch(stream.DepthChannels) {
                case CStreamSettings::DepthChannels_e::Gray:
                    currentValue ="gray";
                    break;
                case CStreamSettings::DepthChannels_e::SplitRgb:
                    currentValue ="splitRgb";
                    break;
                case CStreamSettings::DepthChannels_e::Dithered:
                    currentValue ="dithered";
                    break;
                }

                advancedfx::Message(
                    "%s %s depthChannels gray|splitRgb|dithered\n"
                    "\tgray - Set all 3 channels (RGB) to the same depth value.\n"
                    "\tsplitRgb - Encode depth into 3 channels (RGB).\n"
                    "\tdithered - Dither the depth value into 3 channels (RGB) (similar to https://ReShade.me DrawDepth, reduces perceived bading effects).\n"
                    "Current value: %s\n"
                    , arg0, arg1
                    , currentValue
                ); 
                return;
            } else if(0 == _stricmp("depthMode", arg2)) {
                if(4 <= argC) {
                    char const* arg3 = args->ArgV(3);

                    if(0 == _stricmp("inverse", arg3)) {
                        stream.DepthMode = CStreamSettings::DepthMode_e::Inverse;
                        return;
                    } else if(0 == _stricmp("linear", arg3)) {
                        stream.DepthMode = CStreamSettings::DepthMode_e::Linear;
                        return;
                    } else if(0 == _stricmp("logE", arg3) || 0 == _stricmp("log", arg3)) {
                        stream.DepthMode = CStreamSettings::DepthMode_e::LogE;
                        return;
                    } else if(0 == _stricmp("pyramidalLinear", arg3)) {
                        stream.DepthMode = CStreamSettings::DepthMode_e::PyramidalLinear;
                        return;
                    } else if(0 == _stricmp("pyramidalLogE", arg3) || 0 == _stricmp("pyramidalLog", arg3)) {
                        stream.DepthMode = CStreamSettings::DepthMode_e::PyramidalLogE;
                        return;
                    }
                }

                const char * currentValue = "[unknown]";
                switch(stream.DepthMode) {
                case CStreamSettings::DepthMode_e::Inverse:
                    currentValue ="inverse";
                    break;
                case CStreamSettings::DepthMode_e::Linear:
                    currentValue ="linear";
                    break;
                case CStreamSettings::DepthMode_e::LogE:
                    currentValue ="logE";
                    break;
                    case CStreamSettings::DepthMode_e::PyramidalLinear:
                    currentValue ="pyramidalLinear";
                    break;
                    case CStreamSettings::DepthMode_e::PyramidalLogE:
                    currentValue ="pyramidalLogE";
                    break;
                }

                advancedfx::Message(
                    "%s %s depthMode inverse|linear|logE|pyramidalLinear|pyramidalLogE\n"
                    "\tinverse - Inversed like the game uses.\n"
                    "\tlinear - Linear depth with spherical correction.\n"
                    "\tlogE - Logarithmic depth with spherical correction.\n"
                    "\tpyramidalLinear - Linear depth without spherical correction.\n"
                    "\tpyramidalLogE - Logarithmic depth without spherical correction.\n"
                    "Current value: %s\n"
                    , arg0, arg1
                    , currentValue
                ); 
                return;
            } else if(0 == _stricmp("clear", arg2)) {
                if(4 <= argC) {
                    if(4 == argC) {
                        if(0 == _stricmp("default", args->ArgV(3))) {
                            it->second.ClearOverride = false;
                            return;
                        }
                    } else if(7 == argC) {
                        bool bChanged = false;
                        float r = atof(args->ArgV(3));
                        float g = atof(args->ArgV(4));
                        float b = atof(args->ArgV(5));
                        float a = atof(args->ArgV(6));
                        it->second.ClearOverride = true;
                        it->second.ClearOverrideColor.R = r;
                        it->second.ClearOverrideColor.G = g;
                        it->second.ClearOverrideColor.B = b;
                        it->second.ClearOverrideColor.A = a;
                        return;
                    }
                }

                advancedfx::Message(
                    "%s %s clear default|(<fRed> <fGreen> <fBlue> <fAlpha>) - If to override main clear and in which color (floating point values in range [0.0, 1.0]).\n"
                    , arg0, arg1
                );
                if(!stream.ClearOverride) advancedfx::Message(
                    "Current value: none\n"
                ); else advancedfx::Message(
                        "Current value: %f %f %f %f\n"
                        , stream.ClearOverrideColor.R
                        , stream.ClearOverrideColor.G
                        , stream.ClearOverrideColor.B
                        , stream.ClearOverrideColor.A
                );
                return;
            } else if(0 == _stricmp("clearBeforeUI", arg2)) {
                if(4 <= argC) {
                    if(4 == argC) {
                        if(0 == _stricmp("none", args->ArgV(3))) {
                            it->second.ClearBeforeUi = false;
                            return;
                        }
                    } else if(7 == argC) {
                        bool bChanged = false;
                        float r = atof(args->ArgV(3));
                        float g = atof(args->ArgV(4));
                        float b = atof(args->ArgV(5));
                        float a = atof(args->ArgV(6));
                        it->second.ClearBeforeUi = true;
                        it->second.ClearBeforeUiColor.R = r;
                        it->second.ClearBeforeUiColor.G = g;
                        it->second.ClearBeforeUiColor.B = b;
                        it->second.ClearBeforeUiColor.A = a;
                        return;
                    }
                }

                advancedfx::Message(
                    "%s %s clearBeforeUI none|(<fRed> <fGreen> <fBlue> <fAlpha>) - Whether or not to clear (none, default) or in which color (floating point values in range [0.0, 1.0]).\n"
                    , arg0, arg1
                );
                if(!stream.ClearBeforeUi) advancedfx::Message(
                    "Current value: none\n"
                ); else advancedfx::Message(
                        "Current value: %f %f %f %f\n"
                        , stream.ClearBeforeUiColor.R
                        , stream.ClearBeforeUiColor.G
                        , stream.ClearBeforeUiColor.B
                        , stream.ClearBeforeUiColor.A
                );
                return;
            } else if(0 == _stricmp("autoForceFullResSmoke", arg2)) {
                if(4 <= argC) {
                    bool bValue = 0 != atoi(args->ArgV(3));
                    bool bChanged = false;
                    for(auto it2=m_Streams.begin();it2!=m_Streams.end();it2++) {
                        bChanged = bChanged || it != it2 && it2->second.AutoForceFullResSmoke != bValue;
                        it2->second.AutoForceFullResSmoke = bValue;
                    }
                    if(bChanged) {
                        advancedfx::Warning("AFXWarning: Value is globally shared and has been changed on other streams.\n");
                    }
                    return;
                }

                advancedfx::Message(
                    "%s %s autoForceFullResSmoke 0|1\n"
                    "Current value: %i\n"
                    , arg0, arg1
                    , stream.AutoForceFullResSmoke ? 1 : 0
                );
                return;
            } else if(0 == _stricmp("beforeCommands", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                g_AfxStreams.Console_Edit_RenderCommands(stream.BeforeCommands, &subArgs);
                return;
            } else if(0 == _stricmp("afterCommands", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                g_AfxStreams.Console_Edit_RenderCommands(stream.AfterCommands, &subArgs);
                return;
            }
            else if(0 == _stricmp("viewModelAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.ViewModelAction, &subArgs);
                return;
            }
            else if(0 == _stricmp("particlesAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.ParticlesAction, &subArgs);
                return;
            }
            else if(0 == _stricmp("firstPersonLegsAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.FirstPersonLegsAction, &subArgs);
                return;
            }
            else if(0 == _stricmp("shellsAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.ShellsAction, &subArgs);
                return;
            }
            else if(0 == _stricmp("weaponsAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.WeaponsAction, &subArgs);
                return;
            }
            else if(0 == _stricmp("playersAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.PlayersAction, &subArgs);
                return;
            }
            else if(0 == _stricmp("worldAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.WorldAction, &subArgs);
                return;
            }
            else if(0 == _stricmp("skyAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.SkyAction, &subArgs);
                return;
            }
            else if(0 == _stricmp("smokeAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.SmokeAction, &subArgs);
                return;
            }
            else if(0 == _stricmp("overlaysAction", arg2)) {
                advancedfx::CSubCommandArgs subArgs(args, 3);
                StreamSettingsActionSubCommand(stream.OverlaysAction, &subArgs);
                return;
            }
        }

        advancedfx::Message(
            "%s %s record [...] - Whether to record.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s capture [...] - When to capture.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s settings [...] - Output settings to use.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s captureType  [...] - The type of capture.\n"
            , arg0, arg1
        );        
        advancedfx::Message(
            "%s %s depthCompositeSmoke [...] - If depth capture wheter or not to composite smoke.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s depthVal [...] - Minimum depth value.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s depthValMax [...] - Maximum depth value.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s depthChannels [...] - How to transform depth into color channels.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s depthMode [...] - How transform the depth view.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s clear  [...] - If and with what color to override the main render target clear (stream background).\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s clearBeforeUI  [...] - If and with what color to clear before Panorama UI.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s autoForceFullResSmoke [...] - When capturing smoke depth: If to force the engine into full resolution smoke passes (recommended). (Globally shared!)\n"
            , arg0, arg1
        );
                                                advancedfx::Message(
            "%s %s beforeCommands [...] - Commands to execute before the stream is rendered.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s afterCommands [...] - Commands to execute before the stream is rendered.\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s viewModelAction [...]\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s particlesAction [...]\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s firstPersonLegsAction [...]\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s shellsAction [...]\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s weaponsAction [...]\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s playersAction [...]\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s worldAction [...]\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s skyAction [...]\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s smokeAction [...]\n"
            , arg0, arg1
        );
        advancedfx::Message(
            "%s %s overlaysAction [...]\n"
            , arg0, arg1
        );
		return;
    }

	advancedfx::Message(
		"%s <sUniqueStreamName> [...] - Edit stream with given name.\n"
		, arg0
	);
}


void CAfxStreams::Console_Print() {
	advancedfx::Message(
		"============================================================\n"
		"name (recording preset)\n"
	);
	std::list<std::map<std::string,CStreamSettings>::iterator> streams[3];
	int index = 0;
	for (auto it = m_Streams.begin(); it != m_Streams.end(); it++)
	{
		if(it->second.Record)
			streams[1].emplace_back(it);
		else
			streams[2].emplace_back(it);
		++index;
	}

	for(int i=0;i<3;i++) {
		if(0 == streams[i].size()) continue;
		advancedfx::Message("\n");
		switch(i) {
		case 0:
            advancedfx::Message("[*] PREVIEWING\n");
			break;
		case 1:
            advancedfx::Message("[R] RECORD ON\n");
			break;
		case 2:
            advancedfx::Message("[-] RECORD OFF\n");
			break;
		}
		for(auto it = streams[i].begin(); it != streams[i].end(); it++) {
			const char * streamName = (*it)->first.c_str();
			const char * settingName = "";
			if(advancedfx::CRecordingSettings * setting =  (*it)->second.Settings) {
				settingName = setting->GetName();
			}
			/*if(i == 0 && streams[i].size() > 1 || it->PreviewSlot > 0) {
				Tier0_Msg("%i: %s (%s) @%i\n", it->Index, streamName, settingName, it->PreviewSlot);
			} else*/ {
				advancedfx::Message("%s (%s)\n", streamName, settingName);
			}
		}
	}

	advancedfx::Message(
		"\n"
		"==== Total streams: %i ====\n",
		index
	);
}

void CAfxStreams::Console_Remove(advancedfx::ICommandArgs* args) {
	int argC = args->ArgC();
	char const* arg0 = args->ArgV(0);

    if(2 <= argC) {
        char const* arg1 = args->ArgV(1);

        auto it = m_Streams.find(arg1);

        if(it == m_Streams.end()) {
            advancedfx::Warning("AFXERROR: No stream named \"%s\" exists.\n", arg1);
            return;            
        }

        m_Streams.erase(it);
        return;
    }

	advancedfx::Message(
		"%s <sUniqueStreamName> [...] - Remove stream with given name.\n"
		, arg0
	);
}

void AfxHookSourceRs_Engine_OnRecordStart(const char * take_folder_path);

extern CamPath g_CamPath;

void CAfxStreams::RecordStart(bool waitOnPresent)
{
	RecordEnd();
	m_RecordedSourceFrameCount.store(0, std::memory_order_release);
	{
		std::lock_guard<std::mutex> lock(g_AfxCaptureWriterFailureMutex);
		g_AfxCaptureWriterFailure = {};
		g_AfxCaptureWriterFailureCount.store(0, std::memory_order_release);
	}

	advancedfx::Message("Starting recording ... ");
	
	if(UTF8StringToWideString(m_RecordName.c_str(), m_TakeDir)
		&& (!m_RecordTakeSubfolder
			|| (m_TakeDir.append(L"\\take"), SuggestTakePath(m_TakeDir.c_str(), 4, m_TakeDir)))
		// Without a take subfolder the caller owns the folder (the render driver creates it first).
		&& CreatePath(m_TakeDir.c_str(), m_TakeDir, !m_RecordTakeSubfolder)
	)
	{
		m_Recording.store(true, std::memory_order_release);
		m_HaveLiveWorldRefKey = false;
		m_LiveWorldRefReused = false;
		g_LiveWorldRefStoredToken.store(0, std::memory_order_release);
		AfxViewportScaler::RequestScrubCacheRelease();
		m_StartMovieWavUsed = false;

		std::string utf8TakeDir;
		bool utf8TakeDirOk = WideStringToUTF8String(m_TakeDir.c_str(), utf8TakeDir);
        SOURCESDK::CS2::Cvar_s * handle_host_framerate = SOURCESDK::CS2::g_pCVar->GetCvar(SOURCESDK::CS2::g_pCVar->FindConVar("host_framerate", false).Get());
        SOURCESDK::CS2::Cvar_s * handle_engine_no_focus_sleep = SOURCESDK::CS2::g_pCVar->GetCvar(SOURCESDK::CS2::g_pCVar->FindConVar("engine_no_focus_sleep", false).Get());
        SOURCESDK::CS2::Cvar_s * handle_r_always_render_all_windows = SOURCESDK::CS2::g_pCVar->GetCvar(SOURCESDK::CS2::g_pCVar->FindConVar("r_always_render_all_windows", false).Get());
        SOURCESDK::CS2::Cvar_s * handle_r_wait_on_present = SOURCESDK::CS2::g_pCVar->GetCvar(SOURCESDK::CS2::g_pCVar->FindConVar("r_wait_on_present", false).Get());
        
        m_UsedHostFramerRateValue = GetOverrideFps();

        if(m_UsedHostFramerRateValue && handle_host_framerate) {
            m_OldValue_host_framerate = handle_host_framerate->m_Value.m_flValue;
            handle_host_framerate->m_Value.m_flValue = GetOverrideFpsValue();
        }

        if(handle_engine_no_focus_sleep) {
            m_OldValue_engine_no_focus_sleep = handle_engine_no_focus_sleep->m_Value.m_i32Value;
            handle_engine_no_focus_sleep->m_Value.m_i32Value = 0;
        }

        if(handle_r_always_render_all_windows) {
            m_OldValue_r_always_render_all_windows = handle_r_always_render_all_windows->m_Value.m_bValue;
            handle_r_always_render_all_windows->m_Value.m_bValue = true;
        }

        if(handle_r_wait_on_present) {
            m_OldValue_r_wait_on_present = handle_r_wait_on_present->m_Value.m_bValue;
            // The capture maps each frame's staging copy one Present later, and that Map blocks
            // until the copy is done, so the recorder does not need the engine to wait for the
            // GPU every frame. Waiting serialises CPU and GPU work: 2026-10-18, de_ancient at
            // 2560x1351, 300 fps renders with the custom lighting off took 10.4 ms per output frame
            // waiting and 8.2 ms without (A/B/B/A, 900 frames each); with the lighting on, 60 fps
            // renders went from 36.6 to 33.3 ms. Every take wrote its full frame count.
            if (waitOnPresent || g_RecordWaitOnPresent.load(std::memory_order_relaxed))
                handle_r_wait_on_present->m_Value.m_bValue = true;
        }

		float host_framerate = m_OverrideFps ? m_OverrideFpsValue : (handle_host_framerate != nullptr ? handle_host_framerate->m_Value.m_flValue : 0);
		double frameTime;
		if (1.0 <= host_framerate) {
			m_StartHostFrameRateValue = host_framerate;
			frameTime = 1.0 / host_framerate;
		}
		else {
			m_StartHostFrameRateValue = host_framerate ? 1.0f / host_framerate : 0.0f;
			frameTime = host_framerate;
		}

		if (0 == frameTime) {
			advancedfx::Warning("You probably forgot to set host_framerate to the FPS you want to record.\n");
			if (nullptr == handle_host_framerate) {
				advancedfx::Warning("You probably forgot to set mirv_streams record fps to the FPS you want to record.\n");
			}
		}

		if(m_CampathAutoSave && 0 < g_CamPath.GetSize())
		{
			std::wstring campathFileName(m_TakeDir);
			campathFileName.append(L"\\campath.xml");
			if(!g_CamPath.Save(campathFileName.c_str()))
				advancedfx::Warning("Error: Failed saving campath.xml to take folder.\n");
		}        

		if (m_CamExport)
		{
			std::wstring camFileName(m_TakeDir);
			camFileName.append(L"\\cam_main.cam");

			m_CamExportSet = true;
			g_S2CamIO.SetCamExport(new CamExport(camFileName.c_str()));
		}

		if(m_RecordScreen->Enabled) {
            auto videoStreamCreator = m_RecordScreen->Settings->CreateOutVideoStreamCreator(
                *this,
                *this,
                m_StartHostFrameRateValue,
                ""
            );
			CreateCapture(videoStreamCreator);
            videoStreamCreator->Release();
		}

        m_AutoForceFullReSmoke = false;
        m_CompositeSmoke = false;
        m_PassNeedsMainReference = false;
        m_PassMainComposes = false;
        // Screen recording captures at BeforePresent, so it always counts as after-UI.
        bool capturesAfterUi = m_RecordScreen && m_RecordScreen->Enabled;

        for(auto it = m_Streams.begin(); it != m_Streams.end(); it++) {
            if(!it->second.Record) continue;
            m_CompositeSmoke = m_CompositeSmoke || it->second.WantsSmokeComposite();
            if(it->second.Capture == CStreamSettings::Capture_e::BeforePresent)
                capturesAfterUi = true;
            m_AutoForceFullReSmoke = m_AutoForceFullReSmoke || it->second.WantsFullResSmoke();

            if(it->second.PassElements == (int)Filmmaker::VisibleElements::OnlyWeapon)
                m_PassNeedsMainReference = true;
            if(it->second.CanCaptureInMainPass()) {
                m_RecordingMainPass.emplace_back(this, it->second);
                if (it->second.IsComposedPass()) m_PassMainComposes = true;
            } else
                m_RecordingExtraPasses.emplace(this, it->second);
        }
        m_RecordingCapturesAfterUi.store(capturesAfterUi, std::memory_order_release);
        bool worldReference = false;
        // Players Only is the NoGun render masked to what is closer than the World Only render of
        // the same frame (render order Main, WorldOnly, NoGun; RenderPassPlan.h says why it is not
        // a chroma repaint). One output-less World Only render supplies that depth when no World
        // Only pass is recorded; with one, the two share the render.
        for(auto it = m_Streams.begin(); it != m_Streams.end(); it++) {
            if(!it->second.Record || it->second.PassElements != (int)Filmmaker::VisibleElements::OnlyPlayers) continue;
            CStreamSettings ref(it->second);
            ref.Name = L"_worldref";
            ref.PassType = (int)Filmmaker::PassType::Depth;
            ref.PassElements = (int)Filmmaker::VisibleElements::OnlyWorld;
            ref.PassReferenceOnly = true;
            m_RecordingExtraPasses.emplace(this, ref);
            worldReference = true;
            break;
        }
        // A Player Matte node reads the same reference, one frame later, on every Beauty plate.
        if (!worldReference && Filmmaker::EffectNodes::NeedsWorldDepthRef()) {
            if (advancedfx::CRecordingSettings* refSettings = advancedfx::CRecordingSettings::GetDefault()) {
                CStreamSettings ref(refSettings);
                ref.Name = L"_worldref";
                ref.PassType = (int)Filmmaker::PassType::Depth;
                ref.PassElements = (int)Filmmaker::VisibleElements::OnlyWorld;
                ref.PassReferenceOnly = true;
                m_RecordingExtraPasses.emplace(this, ref);
            }
        }


        if (m_CompositeSmoke) {
            auto& pRenderPassCommands = g_RenderCommands.EngineThread_GetCommands();
            {
                auto& queue = pRenderPassCommands.BeginReliable;
                queue.Push([]() {
                    g_bCompositeSmoke = true;
                });
            }
        }

		advancedfx::Message("done.\n");

		advancedfx::Message("Recording to \"%s\".\n", utf8TakeDirOk ? utf8TakeDir.c_str() : "?");

		m_StartMovieWavUsed = m_StartMovieWav;

		if (m_StartMovieWavUsed)
		{
            SOURCESDK::CS2::ConCommandHandle handle_startmovie = SOURCESDK::CS2::g_pCVar->FindCommand( "startmovie", false );
            if(handle_startmovie.IsValid()) {
                const char * pszArgs[3] = {"startmovie",ADVANCEDFX_STARTMOVIE_WAV_KEY,"wav"};
                SOURCESDK::CS2::g_pCVar->DispatchConCommand(handle_startmovie, SOURCESDK::CS2::CCommandContext(SOURCESDK::CS2::CT_FIRST_SPLITSCREEN_CLIENT,0), SOURCESDK::CS2::CCommand(3,pszArgs));
            } else advancedfx::Warning("AFXERROR: startmovie command not found, wav recording not possible.");
		}

        AfxHookSourceRs_Engine_OnRecordStart(utf8TakeDirOk ? utf8TakeDir.c_str() : nullptr);
	}
	else
	{
		advancedfx::Message("FAILED");
		advancedfx::Warning("Error: Failed to create directories for \"%s\".\n", m_RecordName.c_str());
	}

}


void AfxHookSourceRs_Engine_OnRecordEnd();

void CAfxStreams::RecordEnd()
{
	if(m_Recording.load(std::memory_order_relaxed))
	{
        g_CurrentPassRenderKey.store(-1, std::memory_order_release);
        AfxHookSourceRs_Engine_OnRecordEnd();

		advancedfx::Message("Finishing recording ... ");
		if (m_StartMovieWavUsed)
		{
            SOURCESDK::CS2::ConCommandHandle handle_endmovie = SOURCESDK::CS2::g_pCVar->FindCommand( "endmovie", false );
            if(handle_endmovie.IsValid()) {
                const char * pszArgs[1] = {"endmovie"};
                SOURCESDK::CS2::g_pCVar->DispatchConCommand(handle_endmovie, SOURCESDK::CS2::CCommandContext(SOURCESDK::CS2::CT_FIRST_SPLITSCREEN_CLIENT,0), SOURCESDK::CS2::CCommand(1,pszArgs));
            } else advancedfx::Warning("AFXERROR: endmovie command not found, stopping the wav recording not possible.");

		}

		if(m_CamExportSet) {
			m_CamExportSet = false;
			g_S2CamIO.SetCamExport(nullptr);
		}

        m_RecordingExtraPasses.clear();
        m_RecordingMainPass.clear();
        m_RecordingCapturesAfterUi.store(false, std::memory_order_release);

        if(m_RecordScreen->Enabled) {
            EndCapture();
        }

        if(m_CompositeSmoke) {
            auto & pRenderPassCommands = g_RenderCommands.EngineThread_GetCommands();
            {
                auto & queue = pRenderPassCommands.FinalizeReliable;
                queue.Push([](){
                    g_bCompositeSmoke = false;
                }); 
            }
            m_CompositeSmoke = false;
        }

        SOURCESDK::CS2::Cvar_s * handle_host_framerate = SOURCESDK::CS2::g_pCVar->GetCvar(SOURCESDK::CS2::g_pCVar->FindConVar("host_framerate", false).Get());
        SOURCESDK::CS2::Cvar_s * handle_engine_no_focus_sleep = SOURCESDK::CS2::g_pCVar->GetCvar(SOURCESDK::CS2::g_pCVar->FindConVar("engine_no_focus_sleep", false).Get());
        SOURCESDK::CS2::Cvar_s * handle_r_always_render_all_windows = SOURCESDK::CS2::g_pCVar->GetCvar(SOURCESDK::CS2::g_pCVar->FindConVar("r_always_render_all_windows", false).Get());
        SOURCESDK::CS2::Cvar_s * handle_r_wait_on_present = SOURCESDK::CS2::g_pCVar->GetCvar(SOURCESDK::CS2::g_pCVar->FindConVar("r_wait_on_present", false).Get());

        if(m_UsedHostFramerRateValue && handle_host_framerate) {
            handle_host_framerate->m_Value.m_flValue = m_OldValue_host_framerate;
        }

        if(handle_r_wait_on_present) {
            handle_r_wait_on_present->m_Value.m_bValue = m_OldValue_r_wait_on_present;
        }

        if(handle_engine_no_focus_sleep) {
            handle_engine_no_focus_sleep->m_Value.m_i32Value = m_OldValue_engine_no_focus_sleep;
        }

        if(handle_r_always_render_all_windows) {
            handle_r_always_render_all_windows->m_Value.m_bValue = m_OldValue_r_always_render_all_windows;
        }

    	advancedfx::Message("done.\n");
	}

	m_Recording.store(false, std::memory_order_release);
}

bool AfxStreams_IsRcording() {
    return g_AfxStreams.GetRecording();
}

bool AfxStreams_RecordingCapturesAfterUi() {
    return g_AfxStreams.GetRecordingCapturesAfterUi();
}

// --- Filmmaker render-job control surface (declared in RenderSystemDX11Hooks.h) ---

bool AfxStreams_RecordStart(bool waitOnPresent) {
    g_AfxStreams.RecordStart(waitOnPresent);
    return g_AfxStreams.GetRecording();
}

void AfxStreams_RecordEnd() {
    g_AfxStreams.RecordEnd();
}

int AfxStreams_GetRecordedSourceFrameCount() {
	return g_AfxStreams.GetRecordedSourceFrameCount();
}

int AfxStreams_GetWriterFailureCount() {
	return g_AfxCaptureWriterFailureCount.load(std::memory_order_acquire);
}

AfxStreamWriterFailure AfxStreams_GetWriterFailure() {
	std::lock_guard<std::mutex> lock(g_AfxCaptureWriterFailureMutex);
	return g_AfxCaptureWriterFailure;
}

const char * AfxStreams_GetRecordNameUtf8() {
    return g_AfxStreams.GetRecordName();
}

void AfxStreams_SetRecordNameUtf8(const char * value) {
    g_AfxStreams.SetRecordName(value ? value : "untitled_rec");
}

bool AfxStreams_GetRecordScreenEnabled() {
    return g_AfxStreams.GetRecordScreenEnabled();
}

void AfxStreams_SetRecordScreenEnabled(bool enabled) {
    g_AfxStreams.SetRecordScreenEnabled(enabled);
}

const char * AfxStreams_GetRecordScreenSettingsName() {
    return g_AfxStreams.GetRecordScreenSettingsName();
}

bool AfxStreams_SetRecordScreenSettingsByName(const char * name) {
    return g_AfxStreams.SetRecordScreenSettingsByName(name);
}

void AfxStreams_GetOverrideFps(bool & outEnabled, float & outValue) {
    outEnabled = g_AfxStreams.GetOverrideFps();
    outValue = g_AfxStreams.GetOverrideFpsValue();
}

void AfxStreams_SetOverrideFps(bool enabled, float value) {
    g_AfxStreams.SetOverrideFps(enabled);
    if (enabled) g_AfxStreams.SetOverrideFpsValue(value);
}

float AfxStreams_GetOutputFpsOverride() {
    return g_AfxStreams.GetOutputFpsOverride();
}

void AfxStreams_SetOutputFpsOverride(float fps) {
    g_AfxStreams.SetOutputFpsOverride(fps);
}

bool AfxStreams_GetCamExport() {
    return g_AfxStreams.CamExport_get();
}

void AfxStreams_SetCamExport(bool enabled) {
    g_AfxStreams.CamExport_set(enabled);
}

bool AfxStreams_GetFormatBmpNotTga() {
    return g_AfxStreams.GetFormatBmpNotTga();
}

void AfxStreams_SetFormatBmpNotTga(bool bmp) {
    g_AfxStreams.SetFormatBmpNotTga(bmp);
}

bool AfxStreams_HasStream(const char * name) {
    return g_AfxStreams.HasStream(name);
}

bool AfxStreams_AddNormalStream(const char * name, bool beforeUi, const char * settingsName) {
    return g_AfxStreams.AddNormalStream(name, beforeUi, settingsName);
}

int AfxStreams_CurrentPassRenderKey() {
    return g_CurrentPassRenderKey.load(std::memory_order_acquire);
}

void AfxStreams_SetLivePassPreview(int passType, int passElements, float depthNear, float depthFar, const float keyOut[3]) {
    std::lock_guard<std::mutex> lock(g_LivePassPreviewMutex);
    g_LivePassPreview.type = passType;
    g_LivePassPreview.elements = passElements;
    g_LivePassPreview.depthNear = depthNear;
    g_LivePassPreview.depthFar = depthFar;
    for (int k = 0; k < 3; ++k) g_LivePassPreview.keyOut[k] = keyOut ? keyOut[k] : 0.0f;
    g_LivePassPreviewType.store(passType, std::memory_order_release);
    const bool wantsPlayerWorldRef = (passType != (int)Filmmaker::PassType::Beauty
        && (passElements == (int)Filmmaker::VisibleElements::OnlyPlayers
            || passElements == (int)Filmmaker::VisibleElements::OnlySelectedPlayer))
        || (Filmmaker::RenderPlayerMatte_HighlightEnabled() && Filmmaker::RenderPlayerMatte_HasTarget());
    g_LiveWorldRefWanted.store(wantsPlayerWorldRef, std::memory_order_release);
}

void AfxStreams_SetSkyKey(bool on, bool live, const float keyOut[3]) {
    std::lock_guard<std::mutex> lock(g_SkyKeyMutex);
    g_SkyKey.on = on;
    g_SkyKey.live = live;
    for (int k = 0; k < 3; ++k) g_SkyKey.keyOut[k] = keyOut ? keyOut[k] : 0.0f;
    g_SkyKeyFlags.store((on ? 1u : 0u) | (live ? 2u : 0u), std::memory_order_release);
}

void AfxStreams_SetPassDepthDebug(bool on) {
    g_PassDepthDebug = on;
}

void AfxStreams_SetPassKeyTolerance(float tolerance) {
    g_PassKeyTolerance = tolerance < 0.0f ? 0.0f : (tolerance > 1.0f ? 1.0f : tolerance);
}

float AfxStreams_GetPassKeyTolerance() {
    return g_PassKeyTolerance;
}

bool AfxStreams_AddPassStream(const char * name, int passType, int passElements, const char * settingsName,
    float depthNear, float depthFar, const float keyOut[3]) {
    return g_AfxStreams.AddPassStream(name, passType, passElements, settingsName, depthNear, depthFar, keyOut);
}



bool AfxStreams_RemoveStream(const char * name) {
    return g_AfxStreams.RemoveStream(name);
}

bool AfxStreams_SetStreamFolder(const char * name, const char * folderUtf8) {
    return g_AfxStreams.SetStreamFolder(name, folderUtf8);
}

bool AfxStreams_GetRecordTakeSubfolder() {
    return g_AfxStreams.GetRecordTakeSubfolder();
}

void AfxStreams_SetRecordTakeSubfolder(bool value) {
    g_AfxStreams.SetRecordTakeSubfolder(value);
}

// --- Camera-editor scaled-preview bridge ----------------------------------------------------
// The editor host (Filmmaker module, main/UI thread) only publishes a request; the actual
// BeforeUi2 push happens on the engine thread in RenderSystemDX11_EngineThread_Prepare, exactly
// like the WantsClearBeforeUi clear, so we never touch g_RenderCommands off the engine thread.
namespace AfxViewportScaler {

    static std::mutex s_RequestMutex;
    static bool s_Active = false;
    static std::atomic<bool> s_ActiveAtomic{ false };
    static float s_Rect[4] = { 0, 0, 0, 0 };
    // Once-per-present latch shared by the queued blit and the render-thread fallback, so a
    // frame can never be scale-blitted twice (a second blit would snapshot the already-scaled
    // frame and shrink it again). Re-armed in Before_Present via RenderThread_OnPresent().
    static std::atomic<bool> s_BlitRanThisPresent{ false };

    // mvm_debug evidence for the scaled preview, summarised once a second at present time:
    // how many presents, how many were blitted by the queued BeforeUi2 path or the render-thread
    // fallback, and how many went out UNSCALED while scaling was requested (the full-size frame
    // behind the panels is what reads as a zoomed / cropped preview). Only counted while logging.
    static std::atomic<unsigned> s_DbgPresents{ 0 }, s_DbgQueued{ 0 }, s_DbgFallback{ 0 }, s_DbgMissed{ 0 };

    // SCRUB FRAME CACHE: the identity of each frame travels main thread -> engine thread (with the
    // frame's scale blit) -> render thread (this present). s_PublishedFrame is the newest the main
    // thread published; s_PresentFrame is the one whose blit ran in THIS present.
    static ScrubCacheFrame s_PublishedFrame;      // under s_RequestMutex
    static ScrubCacheFrame s_PresentFrame;        // render thread
    static bool s_PresentFrameValid = false;      // render thread: this present's queued blit ran
    static ScrubCacheFrame s_LastFrame;           // render thread: newest frame seen (missed presents)
    static std::atomic<unsigned long long> s_CachePoseMismatches{ 0 };

    void ScrubCache_Publish(const ScrubCacheFrame& frame) {
        std::unique_lock<std::mutex> lock(s_RequestMutex);
        s_PublishedFrame = frame;
    }

    // Engine thread: the identity for the frame being prepared. "Whether the pose matches" is
    // decided here, against the camera this frame actually renders with: a frame whose camera is
    // not the path pose at the world's time (another camera owner, smoothing, an identity from a
    // different frame) is shown but never kept.
    static ScrubCacheFrame EngineThread_TakeScrubFrame() {
        ScrubCacheFrame frame;
        {
            std::unique_lock<std::mutex> lock(s_RequestMutex);
            frame = s_PublishedFrame;
        }
        if (frame.id.cameraTick >= 0.0) {
            const float actual[Filmmaker::ScrubCache::kPoseValues] = {
                (float)g_CurrentGameCamera.origin[0], (float)g_CurrentGameCamera.origin[1], (float)g_CurrentGameCamera.origin[2],
                (float)g_CurrentGameCamera.angles[0], (float)g_CurrentGameCamera.angles[1], (float)g_CurrentGameCamera.angles[2],
                g_CurrentGameCamera.fov };
            if (!Filmmaker::ScrubCache::PoseNear(actual, frame.id.pose)) {
                const unsigned long long n = ++s_CachePoseMismatches;
                if (Filmmaker::MvmDebugLog_Active() && (n % 30) == 1)
                    Filmmaker::MvmDebugLog_LinefAlways("scrub.cache",
                        "pose mismatch #%llu world=%.3f camTick=%.3f path=%.2f,%.2f,%.2f/%.2f,%.2f,%.2f fov=%.3f rendered=%.2f,%.2f,%.2f/%.2f,%.2f,%.2f fov=%.3f",
                        n, frame.id.worldTime, frame.id.cameraTick, frame.id.pose[0], frame.id.pose[1], frame.id.pose[2],
                        frame.id.pose[3], frame.id.pose[4], frame.id.pose[5], frame.id.pose[6],
                        actual[0], actual[1], actual[2], actual[3], actual[4], actual[5], actual[6]);
                frame.id.cameraTick = -1.0;
            }
        }
        return frame;
    }

    void SetRequest(bool active, float x0, float y0, float x1, float y1) {
        std::unique_lock<std::mutex> lock(s_RequestMutex);
        s_Active = active;
        s_Rect[0] = x0; s_Rect[1] = y0; s_Rect[2] = x1; s_Rect[3] = y1;
        s_ActiveAtomic.store(active, std::memory_order_release);
    }

    void EngineThread_RunFrame() {
        const bool activeFast = s_ActiveAtomic.load(std::memory_order_acquire);
        const bool recording = g_AfxStreams.GetRecordingCapturesAfterUi();
        const bool ready = g_ViewportScaler.Ready();

        // Diagnostics: log only when the gate decision CHANGES (no per-frame spam).
        static int s_prev = -1;
        const int nowFast = (activeFast ? 1 : 0) | (ready ? 2 : 0) | (recording ? 4 : 0);
        if (!activeFast && nowFast == s_prev)
            return;

        bool active; float rect[4];
        {
            std::unique_lock<std::mutex> lock(s_RequestMutex);
            active = s_Active;
            rect[0] = s_Rect[0]; rect[1] = s_Rect[1]; rect[2] = s_Rect[2]; rect[3] = s_Rect[3];
        }

        // Never bake the shrink into a capture that is taken AFTER this blit (screen recording
        // or a BeforePresent stream). A BeforeUi capture -- the render workspace's clean-plate
        // beauty pass -- is taken BEFORE this queue runs, so the preview can keep its normal
        // scaled look while such a job records. Gating on "recording" alone is what made the
        // game jump to full-screen the moment a render started.
        const int now = (active ? 1 : 0) | (ready ? 2 : 0) | (recording ? 4 : 0);
        if (now != s_prev) {
            s_prev = now;
            advancedfx::Message("[vpscale] eng: active=%d ready=%d rec=%d rect=%.3f %.3f %.3f %.3f\n",
                (int)active, (int)ready, (int)recording, rect[0], rect[1], rect[2], rect[3]);
        }

        if (!active || recording || !ready)
            return;

        CViewportScaler* scaler = &g_ViewportScaler;
        float x0 = rect[0], y0 = rect[1], x1 = rect[2], y1 = rect[3];
        const ScrubCacheFrame frame = EngineThread_TakeScrubFrame();
        g_RenderCommands.EngineThread_GetCommands().BeforeUi2.Push(
            [scaler, x0, y0, x1, y1, frame](ID3D11DeviceContext* pDeviceContext, ID3D11RenderTargetView* pTarget) {
                s_BlitRanThisPresent.store(true, std::memory_order_relaxed);
                if (Filmmaker::MvmDebugLog_Active()) ++s_DbgQueued;
                scaler->Blit(pDeviceContext, pTarget, x0, y0, x1, y1);
                // This present now shows that frame, scaled: the scrub frame cache may keep it.
                s_PresentFrame = frame;
                s_PresentFrameValid = true;
            });
    }

    void RenderThread_MaybeFallbackBlit(ID3D11RenderTargetView* pTarget) {
        if (!pTarget)
            return;
        if (s_BlitRanThisPresent.load(std::memory_order_relaxed))
            return; // the queued path already covered this present
        if (!s_ActiveAtomic.load(std::memory_order_acquire))
            return;
        bool active; float rect[4];
        {
            std::unique_lock<std::mutex> lock(s_RequestMutex);
            active = s_Active;
            rect[0] = s_Rect[0]; rect[1] = s_Rect[1]; rect[2] = s_Rect[2]; rect[3] = s_Rect[3];
        }
        if (!active || g_AfxStreams.GetRecordingCapturesAfterUi() || !g_ViewportScaler.Ready())
            return;
        ID3D11DeviceContext* pContext = nullptr;
        if (g_pDevice) g_pDevice->GetImmediateContext(&pContext);
        if (!pContext)
            return;
        s_BlitRanThisPresent.store(true, std::memory_order_relaxed);
        if (Filmmaker::MvmDebugLog_Active()) ++s_DbgFallback;
        g_ViewportScaler.Blit(pContext, pTarget, rect[0], rect[1], rect[2], rect[3]);
        pContext->Release();
    }

    bool BlitRanThisPresent() {
        return s_BlitRanThisPresent.load(std::memory_order_relaxed);
    }

    // HOLD THE PREVIEW (SetHoldPreview). The last good preview region of the presented frame is kept
    // in s_HeldTex (sized to the preview box, not the full backbuffer); a held or blit-missing
    // present gets it copied back over the same region. Region only, so the panels around the
    // preview -- the timeline playhead under a drag -- stay live.
    static std::atomic<bool> s_HoldRequested{ false };
    static ID3D11Texture2D* s_HeldTex = nullptr;
    static UINT s_HeldWidth = 0;
    static UINT s_HeldHeight = 0;
    static DXGI_FORMAT s_HeldFormat = DXGI_FORMAT_UNKNOWN;
    static D3D11_BOX s_HeldBox = {};
    static bool s_HeldValid = false;
    static ID3D11Texture2D* s_HeldFromCacheTex = nullptr; // non-owning identity of last served cache slot
    static ID3D11Device* s_HeldDevice = nullptr; // a device re-creation drops the held texture
    static ULONGLONG s_HoldStartMs = 0;
    static std::atomic<unsigned> s_DbgHeld{ 0 };
    constexpr ULONGLONG kMaxHoldMs = 500;

    void SetHoldPreview(bool hold) {
        s_HoldRequested.store(hold, std::memory_order_relaxed);
    }

    static std::atomic<bool> s_WorldReloading{ false };
    void SetWorldReloading(bool reloading) {
        s_WorldReloading.store(reloading, std::memory_order_relaxed);
    }
    bool IsWorldReloading() {
        return s_WorldReloading.load(std::memory_order_relaxed);
    }

    static void ReleaseHeld() {
        if (s_HeldTex) { s_HeldTex->Release(); s_HeldTex = nullptr; }
        s_HeldWidth = 0;
        s_HeldHeight = 0;
        s_HeldFormat = DXGI_FORMAT_UNKNOWN;
        s_HeldValid = false;
        s_HeldFromCacheTex = nullptr;
        s_HeldDevice = nullptr;
    }

    // --- Scrub frame cache: storage ------------------------------------------------------------
    // The index and the configuration are shared (main thread looks up and drops, render thread
    // stores) under s_CacheMutex; the textures are created, copied and released on the render
    // thread only. One texture per slot, the size of the preview rect, created on first use.
    static std::mutex s_CacheMutex;
    static Filmmaker::ScrubCache::Index s_CacheIndex;
    static bool s_CacheEnabled = true;
    static int s_CacheBudgetMb = Filmmaker::ScrubCache::kDefaultBudgetMb;
    static bool s_CacheConfigDirty = true;
    static std::atomic<bool> s_CacheHasTextures{ false };
    static std::atomic<bool> s_CacheReleasePending{ false };
    static std::atomic<bool> s_CacheDisabledDirty{ false };
    static std::vector<ID3D11Texture2D*> s_CacheTex;
    static D3D11_TEXTURE2D_DESC s_CacheBbDesc = {};
    static D3D11_BOX s_CacheBox = {};
    static ID3D11Device* s_CacheDevice = nullptr;
    static std::atomic<unsigned long long> s_CacheStores{ 0 }, s_CacheServed{ 0 }, s_CacheServeMissing{ 0 }, s_CacheEvictions{ 0 };
    static std::atomic<unsigned long long> s_CacheBytes{ 0 };
    static std::atomic<unsigned> s_CacheW{ 0 }, s_CacheH{ 0 };

    static UINT CacheBytesPerPixel(DXGI_FORMAT f) {
        switch (f) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_UNORM: return 8;
        case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_TYPELESS: return 16;
        default: return 4;
        }
    }

    // s_CacheMutex held. Render thread only.
    static void ReleaseCacheTextures() {
        for (ID3D11Texture2D*& t : s_CacheTex) if (t) { t->Release(); t = nullptr; }
        s_CacheTex.clear();
        s_HeldFromCacheTex = nullptr;
        s_CacheBytes.store(0, std::memory_order_relaxed);
        s_CacheHasTextures.store(false, std::memory_order_release);
    }

    // s_CacheMutex held. Render thread only.
    static void ReleaseAllCacheLocked() {
        ReleaseCacheTextures();
        s_CacheIndex.Reset(0);
        s_CacheDevice = nullptr;
        s_CacheConfigDirty = true;
        s_CacheReleasePending.store(false, std::memory_order_release);
        s_CacheDisabledDirty.store(false, std::memory_order_release);
    }

    // s_CacheMutex held. Frees every cached frame once the cache is turned off. Runs on every
    // present, with or without an active preview: the toggle can change from the console while no
    // workspace is open, and its VRAM must not wait for one to open.
    static void ReleaseCacheIfDisabled() {
        s_CacheDisabledDirty.store(false, std::memory_order_release);
        if (s_CacheEnabled || (s_CacheIndex.Capacity() == 0 && s_CacheTex.empty())) return;
        const int n = s_CacheIndex.Count();
        ReleaseCacheTextures();
        s_CacheIndex.Reset(0);
        if (Filmmaker::MvmDebugLog_Active())
            Filmmaker::MvmDebugLog_LinefAlways("scrub.cache", "off: released %d frame(s)", n);
    }

    void RequestScrubCacheRelease() {
        s_CacheReleasePending.store(true, std::memory_order_release);
    }

    void EndDevice() {
        ReleaseHeld();
        std::lock_guard<std::mutex> lock(s_CacheMutex);
        ReleaseAllCacheLocked();
    }

    void OnResize() {
        ReleaseHeld();
        std::lock_guard<std::mutex> lock(s_CacheMutex);
        ReleaseAllCacheLocked();
    }

    // s_CacheMutex held. Sizes the cache to this backbuffer and preview rect. Any change of either
    // (window size, layout, device) drops every frame: a frame is a copy of one exact region.
    static bool EnsureCache(const D3D11_TEXTURE2D_DESC& desc, const D3D11_BOX& box) {
        if (!s_CacheEnabled) {
            ReleaseCacheIfDisabled();
            return false;
        }
        const bool same = s_CacheDevice == g_pDevice && s_CacheBbDesc.Width == desc.Width && s_CacheBbDesc.Height == desc.Height
            && s_CacheBbDesc.Format == desc.Format && s_CacheBox.left == box.left && s_CacheBox.top == box.top
            && s_CacheBox.right == box.right && s_CacheBox.bottom == box.bottom;
        if (same && !s_CacheConfigDirty) return s_CacheIndex.Capacity() > 0;
        const int dropped = s_CacheIndex.Count();
        ReleaseCacheTextures();
        const UINT w = box.right - box.left, h = box.bottom - box.top;
        const int capacity = Filmmaker::ScrubCache::CapacityForBudget((uint64_t)s_CacheBudgetMb << 20, w, h, CacheBytesPerPixel(desc.Format));
        s_CacheIndex.Reset(capacity);
        s_CacheTex.assign((size_t)capacity, nullptr);
        if (capacity > 0) s_CacheHasTextures.store(true, std::memory_order_release);
        s_CacheBbDesc = desc;
        s_CacheBox = box;
        s_CacheDevice = g_pDevice;
        s_CacheW.store(w, std::memory_order_relaxed);
        s_CacheH.store(h, std::memory_order_relaxed);
        if (Filmmaker::MvmDebugLog_Active())
            Filmmaker::MvmDebugLog_LinefAlways("scrub.cache", "sized frame=%ux%u format=%d capacity=%d budget=%dMB dropped=%d why=%s",
                w, h, (int)desc.Format, capacity, s_CacheBudgetMb, dropped, s_CacheConfigDirty ? "config" : "window/rect");
        s_CacheConfigDirty = false;
        return capacity > 0;
    }

    void ScrubCache_Configure(bool enabled, int budgetMb) {
        std::lock_guard<std::mutex> lock(s_CacheMutex);
        if (budgetMb < 16) budgetMb = 16;
        if (enabled == s_CacheEnabled && budgetMb == s_CacheBudgetMb) return;
        s_CacheEnabled = enabled;
        s_CacheBudgetMb = budgetMb;
        s_CacheConfigDirty = true;
        if (!enabled) s_CacheDisabledDirty.store(true, std::memory_order_release);
    }

    int ScrubCache_Find(double tick, uint64_t revision, Filmmaker::ScrubCache::Index::Entry* out) {
        std::lock_guard<std::mutex> lock(s_CacheMutex);
        if (!s_CacheEnabled) return -1;
        const int slot = s_CacheIndex.Find(tick, revision);
        if (slot >= 0 && out) *out = s_CacheIndex.At(slot);
        return slot;
    }
    int ScrubCache_DropOtherRevisions(uint64_t revision) { std::lock_guard<std::mutex> lock(s_CacheMutex); return s_CacheIndex.DropOtherRevisions(revision); }
    int ScrubCache_DropSlot(int slot) { std::lock_guard<std::mutex> lock(s_CacheMutex); return s_CacheIndex.DropSlot(slot); }
    int ScrubCache_Clear() {
        std::lock_guard<std::mutex> lock(s_CacheMutex);
        const int dropped = s_CacheIndex.Clear();
        s_CacheReleasePending.store(true, std::memory_order_release);
        return dropped;
    }

    void ScrubCache_GetStats(ScrubCacheStats& out) {
        {
            std::lock_guard<std::mutex> lock(s_CacheMutex);
            out.enabled = s_CacheEnabled;
            out.frames = s_CacheIndex.Count();
            out.capacity = s_CacheIndex.Capacity();
        }
        out.width = s_CacheW.load(std::memory_order_relaxed);
        out.height = s_CacheH.load(std::memory_order_relaxed);
        out.bytes = s_CacheBytes.load(std::memory_order_relaxed);
        out.stores = s_CacheStores.load(std::memory_order_relaxed);
        out.served = s_CacheServed.load(std::memory_order_relaxed);
        out.serveMissing = s_CacheServeMissing.load(std::memory_order_relaxed);
        out.evictions = s_CacheEvictions.load(std::memory_order_relaxed);
        out.poseMismatches = s_CachePoseMismatches.load(std::memory_order_relaxed);
    }

    // Render thread, s_CacheMutex held, cache sized. Keeps this present's preview region when its
    // identity says it is a played frame of its own tick, then shows a cached frame if the main
    // thread asked for one. Returns the served texture when the preview now shows a cached frame.
    static ID3D11Texture2D* CacheStoreAndServe(ID3D11DeviceContext* ctx, ID3D11Texture2D* bb, const D3D11_BOX& box,
        bool haveIdentity, const ScrubCacheFrame& frame) {
        const UINT w = box.right - box.left, h = box.bottom - box.top;
        if (haveIdentity) {
            const Filmmaker::ScrubCache::Index::Store st = s_CacheIndex.PlanStore(frame.id, frame.nearTick);
            if (st.slot >= 0) {
                ID3D11Texture2D*& tex = s_CacheTex[(size_t)st.slot];
                if (!tex) {
                    D3D11_TEXTURE2D_DESC td = s_CacheBbDesc;
                    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
                    td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
                    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = 0; td.CPUAccessFlags = 0; td.MiscFlags = 0;
                    if (FAILED(g_pDevice->CreateTexture2D(&td, nullptr, &tex))) tex = nullptr;
                    else {
                        s_CacheBytes.fetch_add((unsigned long long)w * h * CacheBytesPerPixel(td.Format), std::memory_order_relaxed);
                        s_CacheHasTextures.store(true, std::memory_order_release);
                    }
                }
                if (tex) {
                    if (tex == s_HeldFromCacheTex) s_HeldFromCacheTex = nullptr;
                    ctx->CopySubresourceRegion(tex, 0, 0, 0, 0, bb, 0, &box);
                    s_CacheIndex.Commit(st.slot, frame.id);
                    ++s_CacheStores;
                    if (st.evicted) {
                        const unsigned long long n = ++s_CacheEvictions;
                        if (Filmmaker::MvmDebugLog_Active() && (n % 16) == 1)
                            Filmmaker::MvmDebugLog_LinefAlways("scrub.cache", "evict #%llu tick=%d for tick=%d near=%.2f frames=%d",
                                n, st.evictedTick, Filmmaker::ScrubCache::SlotTick(frame.id.worldTime), frame.nearTick, s_CacheIndex.Count());
                    }
                }
            }
        }
        if (!frame.serve) return nullptr;
        const int slot = s_CacheIndex.Find(frame.serveTick, frame.id.revision);
        if (slot < 0 || !s_CacheTex[(size_t)slot]) { ++s_CacheServeMissing; return nullptr; }
        ID3D11Texture2D* servedTex = s_CacheTex[(size_t)slot];
        const D3D11_BOX src = { 0, 0, 0, w, h, 1 };
        ctx->CopySubresourceRegion(bb, 0, box.left, box.top, 0, servedTex, 0, &src);
        ++s_CacheServed;
        return servedTex;
    }

    // Returns true when this present shows the held region (or a cached frame) instead of what was
    // rendered.
    //
    // Two reasons to hold, with different limits:
    //   * a MISSED blit -- the frame under the preview is the unscaled world. During a demo seek the
    //     engine builds no scene frame for many presents and re-presents the UI over the LAST world
    //     it rendered, so the before-UI callback that runs both blits is never queued and nothing
    //     CAN scale them (measured 2026-10-16 while dragging backward: 45-70% of presents,
    //     fallback=0). The held frame is the newest correctly scaled one -- the same world the
    //     engine re-shows behind the panels -- so it is used for as long as the misses last;
    //   * a scrub's REQUEST (SetHoldPreview) over frames that did blit -- a restore and its play-in.
    //     Those are real frames, so the hold gives up after kMaxHoldMs rather than freeze the preview.
    // A frame served from the scrub frame cache replaces both, and becomes the frame to fall back on.
    static bool HoldOrCapturePreview(bool active, bool recording, bool blitRan, const float rect[4]) {
        const bool requested = s_HoldRequested.load(std::memory_order_relaxed);
        // A level load (SetWorldReloading): nothing is held, and the old world's frame & scrub cache are dropped.
        if (s_WorldReloading.load(std::memory_order_relaxed)) {
            ReleaseHeld();
            if (s_CacheHasTextures.load(std::memory_order_acquire) || s_CacheReleasePending.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lock(s_CacheMutex);
                ReleaseAllCacheLocked();
            }
            return false;
        }
        const bool holdWanted = requested || !blitRan;
        if (!requested) s_HoldStartMs = 0;
        // This present's identity (its queued blit ran) or, for a missed present, the newest one: a
        // serve request outlives the presents the engine re-shows without a scene.
        const bool haveIdentity = blitRan && s_PresentFrameValid;
        if (haveIdentity) s_LastFrame = s_PresentFrame;
        // Idle VRAM: release held preview, temp scratch, and scrub frame cache once the scaled
        // preview has been off for a couple of seconds; reopening a workspace allocates on demand.
        static unsigned s_InactivePresents = 0;
        if (active) s_InactivePresents = 0;
        else if (s_InactivePresents < 0xFFFFFFFFu && ++s_InactivePresents == 120) {
            ReleaseHeld();
            g_ViewportScaler.ReleaseTemp();
            if (s_CacheHasTextures.load(std::memory_order_acquire) || s_CacheReleasePending.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lock(s_CacheMutex);
                ReleaseAllCacheLocked();
            }
        }
        const bool anyRecording = g_AfxStreams.GetRecording();
        if (!active || recording || !g_pSwapChain || !g_pDevice) {
            if (recording) ReleaseHeld();
            else s_HeldValid = false;
            const bool needRelease = s_CacheReleasePending.load(std::memory_order_acquire)
                || (anyRecording && s_CacheHasTextures.load(std::memory_order_acquire));
            const bool needDisable = s_CacheDisabledDirty.load(std::memory_order_acquire);
            if (needRelease || needDisable) {
                std::lock_guard<std::mutex> lock(s_CacheMutex);
                if (needRelease) ReleaseAllCacheLocked();
                else ReleaseCacheIfDisabled();
            }
            return false;
        }

        ID3D11Texture2D* bb = nullptr;
        if (FAILED(g_pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) || !bb) return false;
        D3D11_TEXTURE2D_DESC desc = {};
        bb->GetDesc(&desc);
        auto px = [](float f, UINT n) { const float v = f * (float)n; return (UINT)(v < 0 ? 0 : (v > (float)n ? (float)n : v)); };
        D3D11_BOX box = { px(rect[0], desc.Width), px(rect[1], desc.Height), 0, px(rect[2], desc.Width), px(rect[3], desc.Height), 1 };
        bool held = false;
        if (desc.SampleDesc.Count == 1 && box.right > box.left + 1 && box.bottom > box.top + 1) {
            const UINT w = box.right - box.left;
            const UINT h = box.bottom - box.top;
            if (!s_HeldTex || s_HeldDevice != g_pDevice || s_HeldWidth != w || s_HeldHeight != h
                || s_HeldFormat != desc.Format) {
                ReleaseHeld();
                D3D11_TEXTURE2D_DESC td = desc;
                td.Width = w; td.Height = h;
                td.MipLevels = 1; td.ArraySize = 1; td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = 0; td.CPUAccessFlags = 0; td.MiscFlags = 0;
                if (SUCCEEDED(g_pDevice->CreateTexture2D(&td, nullptr, &s_HeldTex))) {
                    s_HeldWidth = w; s_HeldHeight = h; s_HeldFormat = desc.Format; s_HeldDevice = g_pDevice;
                }
                else s_HeldTex = nullptr;
            }
            ID3D11DeviceContext* ctx = nullptr;
            g_pDevice->GetImmediateContext(&ctx);
            ID3D11Texture2D* servedTex = nullptr;
            if (ctx && !anyRecording) {
                std::lock_guard<std::mutex> lock(s_CacheMutex);
                if (s_CacheReleasePending.exchange(false, std::memory_order_acq_rel))
                    ReleaseAllCacheLocked();
                if (EnsureCache(desc, box))
                    servedTex = CacheStoreAndServe(ctx, bb, box, haveIdentity, haveIdentity ? s_PresentFrame : s_LastFrame);
            } else if (anyRecording && (s_CacheHasTextures.load(std::memory_order_acquire) || s_CacheReleasePending.load(std::memory_order_acquire))) {
                std::lock_guard<std::mutex> lock(s_CacheMutex);
                ReleaseAllCacheLocked();
            }
            if (ctx && s_HeldTex) {
                const bool sameBox = s_HeldValid && box.left == s_HeldBox.left && box.top == s_HeldBox.top
                    && box.right == s_HeldBox.right && box.bottom == s_HeldBox.bottom;
                const ULONGLONG nowMs = GetTickCount64();
                if (requested && !s_HoldStartMs) s_HoldStartMs = nowMs;
                const bool withinCap = !blitRan || nowMs - s_HoldStartMs < kMaxHoldMs;
                if (servedTex) {
                    // The cached frame is what the preview shows: hold on to it, not to an older one.
                    // Skip copying when the exact same cached texture is already mirrored in s_HeldTex.
                    if (!(sameBox && s_HeldFromCacheTex == servedTex)) {
                        ctx->CopyResource(s_HeldTex, servedTex);
                        s_HeldBox = box;
                        s_HeldValid = true;
                        s_HeldFromCacheTex = servedTex;
                    }
                    held = true;
                } else if (holdWanted && sameBox && withinCap) {
                    const D3D11_BOX heldSrc = { 0, 0, 0, w, h, 1 };
                    ctx->CopySubresourceRegion(bb, 0, box.left, box.top, 0, s_HeldTex, 0, &heldSrc);
                    held = true;
                    if (Filmmaker::MvmDebugLog_Active()) ++s_DbgHeld;
                } else if (blitRan && !s_HoldRequested.load(std::memory_order_relaxed)
                    && !(haveIdentity && s_PresentFrame.id.valid && !s_PresentFrame.id.played)) {
                    // A settled, correctly scaled frame: the one to fall back on. Never one whose own
                    // identity says the world has not been played into since its restore (bind-pose
                    // players), whatever the hold flag -- which reaches this thread a frame apart.
                    ctx->CopySubresourceRegion(s_HeldTex, 0, 0, 0, 0, bb, 0, &box);
                    s_HeldBox = box;
                    s_HeldValid = true;
                    s_HeldFromCacheTex = nullptr;
                }
            }
            if (ctx) ctx->Release();
        }
        bb->Release();
        return held;
    }

    // EVERY BREAK, NUMBERED. The once-a-second summary below says THAT presents went out wrong;
    // this says when each break started, why (VpScaleBreakMath.h), what the request, backbuffer,
    // window and last blit were at that moment, and how many presents it lasted. Counted always
    // (cheap: one swapchain GetDesc and one lock-free client-size read per present), logged while mvm_debug runs.
    static Filmmaker::VpScaleBreak::Tracker s_BreakTracker;
    static std::atomic<unsigned> s_BreaksTotal{ 0 }, s_BreaksOpen{ 0 };
    static std::atomic<unsigned> s_BreaksByReason[Filmmaker::VpScaleBreak::kReasonCount];

    static void TrackBreaks() {
        using namespace Filmmaker::VpScaleBreak;
        Present p;
        if (s_ActiveAtomic.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lock(s_RequestMutex);
            p.active = s_Active;
            for (int i = 0; i < 4; ++i) p.rect[i] = s_Rect[i];
        }
        p.recording = g_AfxStreams.GetRecordingCapturesAfterUi();
        p.blitRan = s_BlitRanThisPresent.load(std::memory_order_relaxed);
        // A missed blit covered by the held preview never reaches the screen: not a break.
        if (HoldOrCapturePreview(p.active, p.recording, p.blitRan, p.rect)) p.blitRan = true;
        DXGI_SWAP_CHAIN_DESC desc = {};
        if (g_pSwapChain && SUCCEEDED(g_pSwapChain->GetDesc(&desc))) {
            p.bbW = (int)desc.BufferDesc.Width;
            p.bbH = (int)desc.BufferDesc.Height;
        }
        Filmmaker::WindowResize_GetClientSize(p.clientW, p.clientH);
        UINT lbW = 0, lbH = 0;
        if (p.active) g_ViewportScaler.GetLastBlit(lbW, lbH, p.vp);

        const unsigned raw = Classify(p);
        const Tracker::Event ev = s_BreakTracker.Step(raw);
        s_BreaksTotal.store(s_BreakTracker.breaks, std::memory_order_relaxed);
        s_BreaksOpen.store(s_BreakTracker.open, std::memory_order_relaxed);
        for (int b = 0; b < kReasonCount; ++b)
            s_BreaksByReason[b].store(s_BreakTracker.perReason[b], std::memory_order_relaxed);
        if (ev == Tracker::Event::None)
            return;
        if (Filmmaker::MvmDebugLog_Active()) {
            char reasons[64] = { 0 };
            for (int b = 0; b < kReasonCount; ++b) {
                if (!(s_BreakTracker.open & (1u << b))) continue;
                if (reasons[0]) strncat_s(reasons, ",", _TRUNCATE);
                strncat_s(reasons, ReasonName(b), _TRUNCATE);
            }
            if (ev == Tracker::Event::Closed) {
                Filmmaker::MvmDebugLog_LinefAlways("vpscale.break",
                    "#%u recovered after %u presents", s_BreakTracker.breaks, s_BreakTracker.presentsOpen);
            } else {
                Filmmaker::MvmDebugLog_LinefAlways("vpscale.break",
                    "#%u %s %s | totals missed=%u stale=%u stretched=%u | active=%d rec=%d blit=%d bb=%dx%d client=%dx%d rect=%.3f %.3f %.3f %.3f lastVp=%.0f %.0f %.0f %.0f (lastBb=%ux%u)",
                    s_BreakTracker.breaks, ev == Tracker::Event::Opened ? "OPEN" : "now", reasons,
                    s_BreakTracker.perReason[0], s_BreakTracker.perReason[1], s_BreakTracker.perReason[2],
                    p.active ? 1 : 0, p.recording ? 1 : 0, p.blitRan ? 1 : 0, p.bbW, p.bbH, p.clientW, p.clientH,
                    p.rect[0], p.rect[1], p.rect[2], p.rect[3], p.vp[0], p.vp[1], p.vp[2], p.vp[3], lbW, lbH);
            }
        }
        if (ev == Tracker::Event::Closed) s_BreakTracker.ResetLength();
    }

    void BreakCounts(unsigned& total, unsigned& missed, unsigned& stale, unsigned& stretched, unsigned& openReasons) {
        total = s_BreaksTotal.load(std::memory_order_relaxed);
        missed = s_BreaksByReason[0].load(std::memory_order_relaxed);
        stale = s_BreaksByReason[1].load(std::memory_order_relaxed);
        stretched = s_BreaksByReason[2].load(std::memory_order_relaxed);
        openReasons = s_BreaksOpen.load(std::memory_order_relaxed);
    }

    void RenderThread_OnPresent() {
        TrackBreaks();
        if (Filmmaker::MvmDebugLog_Active()) {
            bool active; float rect[4];
            {
                std::unique_lock<std::mutex> lock(s_RequestMutex);
                active = s_Active;
                rect[0] = s_Rect[0]; rect[1] = s_Rect[1]; rect[2] = s_Rect[2]; rect[3] = s_Rect[3];
            }
            ++s_DbgPresents;
            const bool missed = active && !s_BlitRanThisPresent.load(std::memory_order_relaxed)
                && !g_AfxStreams.GetRecordingCapturesAfterUi();
            if (missed) ++s_DbgMissed;
            static ULONGLONG s_lastLog = 0;
            const ULONGLONG nowMs = GetTickCount64();
            if (nowMs - s_lastLog >= 1000 && (active || s_DbgMissed.load())) {
                s_lastLog = nowMs;
                UINT bbW = 0, bbH = 0; float vp[4] = { 0, 0, 0, 0 };
                const bool ran = g_ViewportScaler.GetLastBlit(bbW, bbH, vp);
                Filmmaker::MvmDebugLog_LinefAlways("vpscale.present",
                    "active=%d presents=%u queued=%u fallback=%u MISSED=%u held=%u rect=%.3f %.3f %.3f %.3f lastBlit=%d bb=%ux%u vp=%.0f %.0f %.0f %.0f",
                    active ? 1 : 0, s_DbgPresents.exchange(0), s_DbgQueued.exchange(0), s_DbgFallback.exchange(0),
                    s_DbgMissed.exchange(0), s_DbgHeld.exchange(0), rect[0], rect[1], rect[2], rect[3], ran ? 1 : 0, bbW, bbH,
                    vp[0], vp[1], vp[2], vp[3]);
                ScrubCacheStats cs;
                ScrubCache_GetStats(cs);
                static unsigned long long s_lastStores = 0, s_lastServed = 0, s_lastMissing = 0, s_lastEvict = 0, s_lastMismatch = 0;
                if (cs.stores != s_lastStores || cs.served != s_lastServed || cs.serveMissing != s_lastMissing) {
                    Filmmaker::MvmDebugLog_LinefAlways("scrub.cache",
                        "present frames=%d/%d %ux%u vram=%lluMB stored=%llu served=%llu serveMissing=%llu evicted=%llu poseMismatch=%llu",
                        cs.frames, cs.capacity, cs.width, cs.height, cs.bytes >> 20, cs.stores - s_lastStores, cs.served - s_lastServed,
                        cs.serveMissing - s_lastMissing, cs.evictions - s_lastEvict, cs.poseMismatches - s_lastMismatch);
                }
                s_lastStores = cs.stores; s_lastServed = cs.served; s_lastMissing = cs.serveMissing;
                s_lastEvict = cs.evictions; s_lastMismatch = cs.poseMismatches;
            }
        }
        s_BlitRanThisPresent.store(false, std::memory_order_relaxed);
        s_PresentFrameValid = false;
    }

    bool GetLastBlit(int& bbW, int& bbH, float& vx, float& vy, float& vw, float& vh) {
        UINT w = 0, h = 0; float vp[4] = { 0, 0, 0, 0 };
        bool ran = g_ViewportScaler.GetLastBlit(w, h, vp);
        bbW = (int)w; bbH = (int)h; vx = vp[0]; vy = vp[1]; vw = vp[2]; vh = vp[3];
        return ran;
    }

} // namespace AfxViewportScaler

// --- Fisheye bridge --------------------------------------------------------------------------
// Same request/push contract as AfxViewportScaler above: the Filmmaker module on the main/UI
// thread only publishes a request; the BeforeUi2 push happens on the engine
// thread. Runs BEFORE the viewport-scaler push (see RenderSystemDX11_EngineThread_Prepare) so
// a scaled Config/editor preview shows the distortion inside the preview rect. Unlike the
// scaler, this pass is NOT gated on recording: the fisheye is a look effect that should bake
// into captures.
namespace AfxFisheye {

    static std::mutex s_RequestMutex;
    static bool s_Active = false;
    static float s_Strength = 1.0f;

    void SetRequest(bool active, float strength) {
        std::unique_lock<std::mutex> lock(s_RequestMutex);
        s_Active = active;
        s_Strength = strength;
    }

    void EngineThread_RunFrame() {
        bool active; float strength;
        {
            std::unique_lock<std::mutex> lock(s_RequestMutex);
            active = s_Active;
            strength = s_Strength;
        }

        if (!active || !g_FisheyePass.Ready())
            return;

        CFisheyePass* pass = &g_FisheyePass;
        g_RenderCommands.EngineThread_GetCommands().BeforeUi2.Push(
            [pass, strength](ID3D11DeviceContext* pDeviceContext, ID3D11RenderTargetView* pTarget) {
                pass->Apply(pDeviceContext, pTarget, strength);
            });
    }

} // namespace AfxFisheye

const wchar_t * AfxStreams_GetTakeDir() {
    return g_AfxStreams.GetTakeDir();
}

bool g_bEngine_ReShade_Enabled = true;
bool g_bEngine_ReShade_FoceSmokeFullresPass = true;

void RenderSystemDX11_EngineThread_Prepare() {
    if(g_bEngine_ReShade_Enabled && g_bEngine_ReShade_FoceSmokeFullresPass && g_ReShadeAdvancedfx.IsConnected()) {
        Update_smoke_volume_lod_ratio_change(0.0f);
        Update_r_csgo_mboit_force_mixed_resolution(false);
    }

    g_AfxStreams.EngineThread_Prepare();


    // Phase B directional shadow maps (captured CSM atlas). Independent of engine Shadows UI,
    // but borrows live cascade fills when enabled so the atlas still updates.
    {
        AfxContactShadowRequest request;
        if (AfxContactShadow::Active(&request)) {
            CContactShadowPass* pass = AfxContactShadow::Pass();
            if (pass && pass->Ready()) {
                const float yaw = Filmmaker::LightFx_SunYaw();
                const float pitch = Filmmaker::LightFx_SunPitch();
                struct CamPack {
                    float origin[3];
                    float angles[3];
                    float proj[16];
                } cam = {};
                cam.origin[0] = (float)g_CurrentGameCamera.origin[0];
                cam.origin[1] = (float)g_CurrentGameCamera.origin[1];
                cam.origin[2] = (float)g_CurrentGameCamera.origin[2];
                cam.angles[0] = (float)g_CurrentGameCamera.angles[0];
                cam.angles[1] = (float)g_CurrentGameCamera.angles[1];
                cam.angles[2] = (float)g_CurrentGameCamera.angles[2];
                SOURCESDK::VMatrix projectionMatrix;
                g_EngineThread_ProjectionMatrix.Get(projectionMatrix);
                cam.proj[0] = projectionMatrix.m[0][0]; cam.proj[1] = projectionMatrix.m[0][1];
                cam.proj[2] = projectionMatrix.m[0][2]; cam.proj[3] = projectionMatrix.m[0][3];
                cam.proj[4] = projectionMatrix.m[1][0]; cam.proj[5] = projectionMatrix.m[1][1];
                cam.proj[6] = projectionMatrix.m[1][2]; cam.proj[7] = projectionMatrix.m[1][3];
                cam.proj[8] = projectionMatrix.m[2][0]; cam.proj[9] = projectionMatrix.m[2][1];
                cam.proj[10] = projectionMatrix.m[2][2]; cam.proj[11] = projectionMatrix.m[2][3];
                cam.proj[12] = projectionMatrix.m[3][0]; cam.proj[13] = projectionMatrix.m[3][1];
                cam.proj[14] = projectionMatrix.m[3][2]; cam.proj[15] = projectionMatrix.m[3][3];
                g_RenderCommands.EngineThread_GetCommands().BeforeUi2.Push(
                    [pass, yaw, pitch, request, cam](ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target) {
                        ID3D11DepthStencilView* dsv = nullptr;
                        ctx->OMGetRenderTargets(0, nullptr, &dsv);
                        ID3D11ShaderResourceView* atlas = Filmmaker::CustomShadowAtlas_Srv();
                        const UINT aw = Filmmaker::CustomShadowAtlas_Width();
                        const UINT ah = Filmmaker::CustomShadowAtlas_Height();
                        pass->Apply(ctx, target,
                            dsv ? dsv : g_pCurrentDepthStencilView,
                            yaw, pitch, request.strength, request.stepPixels,
                            request.thickness, request.steps,
                            cam.origin, cam.angles, cam.proj,
                            atlas, aw, ah);
                        Filmmaker::PostPassShared::InvalidateSceneColor();
                        if (dsv) dsv->Release();
                        Filmmaker::CustomShadowFx_OnDiagFrame();
                    });
            }
        }
    }

    // Queue this frame's fisheye pass next, so a scaled
    // Config/editor preview blit below snapshots the already-distorted frame.
    AfxFisheye::EngineThread_RunFrame();

    // Queue this frame's camera-editor scaled-preview blit (if requested + not recording).
    AfxViewportScaler::EngineThread_RunFrame();

    {
        auto& pRenderPassCommands = g_RenderCommands.EngineThread_GetCommands();
        auto& queue = pRenderPassCommands.BeginReliable;
        SOURCESDK::VMatrix projectionMatrix;
        g_EngineThread_ProjectionMatrix.Get(projectionMatrix);
        queue.Push([projectionMatrix]() {
            g_RenderThread_ProjectionMatrix.Set(projectionMatrix);
        });
        Filmmaker::Environment::Matrix environmentProjection;
        memcpy(environmentProjection.data(), projectionMatrix.m, sizeof(projectionMatrix.m));
        Filmmaker::Environment::Matrix environmentWorldToClip;
        memcpy(environmentWorldToClip.data(), g_WorldToScreenMatrix.m, sizeof(g_WorldToScreenMatrix.m));
        auto environmentFrame = Filmmaker::Environment::CaptureFrame(environmentProjection, environmentWorldToClip);
        environmentFrame.exporting = AfxStreams_IsRcording() && !Filmmaker::Relight::PreviewCapture();
        std::shared_ptr<Filmmaker::RtLighting::RtActorFrameSnapshot> rtActorPoses;
        {
            static bool s_rtWasActiveMain = false;
            static double s_rtPrevMainTime = 0.0;
            static bool s_rtHasPrevMainTime = false;
            const bool rtActiveNow = Filmmaker::RtLighting::RtLightingPipeline::Instance().IsActive();
            if (rtActiveNow) Filmmaker::Environment::CaptureHeldWeapon(environmentFrame);
            if (rtActiveNow || s_rtWasActiveMain) {
                float dt = 1.0f / 60.0f;
                if (s_rtHasPrevMainTime) {
                    const double deltaT = environmentFrame.time - s_rtPrevMainTime;
                    if (std::fabs(deltaT) <= 1e-6) dt = 0.0f;
                    else if (deltaT > 0.0 && deltaT < 0.25) dt = float(deltaT);
                }
                s_rtPrevMainTime = environmentFrame.time;
                s_rtHasPrevMainTime = true;
                rtActorPoses = Filmmaker::RtLighting::RtLightingPipeline::Instance().RunMainThreadFrame(dt, &environmentFrame);            }
            s_rtWasActiveMain = rtActiveNow;
        }
        Filmmaker::WorldWarp::FrameInput worldWarpFrame;
        if (Filmmaker::WorldWarp_PrepareFrame(environmentWorldToClip.data(), environmentFrame.time,
                environmentFrame.occlusion ? environmentFrame.occlusion->skyboxScale : 0.f, worldWarpFrame))
            queue.Push([worldWarpFrame]() { Filmmaker::WorldWarp::SetFrame(worldWarpFrame); });
        // Depth of field blurs a smoke at its own distance, and a Player Matte hides a player behind
        // one, so both need the smokes even while the Environment, which collects them, is off.
        std::vector<Filmmaker::Environment::SmokeVolume> lensSmokes;
        if (!environmentFrame.active && (Filmmaker::LensFx_DofOn() || Filmmaker::EffectNodes::Active()))
            Filmmaker::Environment::CaptureSmokeVolumes(lensSmokes);
        queue.Push([frame = std::move(environmentFrame), smokes = std::move(lensSmokes), poses = std::move(rtActorPoses)]() mutable {
            Filmmaker::RtLighting::RtLightingPipeline::Instance().PublishActorPoses(std::move(poses));
            RefreshHotPathFeatureFlags();
            g_EnvironmentFrame = std::move(frame);
            g_LensSmokes = std::move(smokes);
            g_EnvironmentActive.store(g_EnvironmentFrame.active, std::memory_order_relaxed);
            const bool rtActiveRender = Filmmaker::RtLighting::RtLightingPipeline::Instance().IsActive();
            g_RtActive.store(rtActiveRender, std::memory_order_relaxed);
            g_RtSyncARanThisPresent = false;
            g_RtTonemapRanThisPresent = false;
            g_RtTonemapInterceptedThisPresent = false;
            g_RtHasCurrViewProj = false;
            if ((rtActiveRender || Filmmaker::RtLighting::RtLightingPipeline::Instance().IsInitialized()) && g_pDevice) {
                ID3D11DeviceContext* rtCtx = nullptr;
                g_pDevice->GetImmediateContext(&rtCtx);
                if (rtCtx) {
                    AfxRtEnsureInitializedAndBeginFrame(g_pDevice, rtCtx, g_EnvironmentFrame);
                    rtCtx->Release();
                }
            }
            if (g_EnvironmentFrame.active)
                g_EnvironmentGraceFrames.store(2, std::memory_order_relaxed);
            if (!rtActiveRender)
                Filmmaker::Environment::PrepareNativeMaterialFrame(g_EnvironmentFrame);
            static bool s_envCallbacksRegistered = false;
            if (!s_envCallbacksRegistered) {
                s_envCallbacksRegistered = true;
                Filmmaker::Environment::SetLightingProofShadowPass([](ID3D11DeviceContext* ctx,const Filmmaker::Environment::Frame& frame,Filmmaker::Environment::Matrix* matrices,ID3D11ShaderResourceView** atlas){
                    const bool own=g_bInOwnDraw;g_bInOwnDraw=true;
                    const bool ready=Filmmaker::Environment::PrepareLightingProofShadows(ctx,frame,matrices,atlas);
                    g_bInOwnDraw=own;return ready;
                });
                Filmmaker::Environment::SetMapLightShadowPass([](ID3D11DeviceContext* ctx,const Filmmaker::Environment::Frame& frame,const Filmmaker::Environment::Vec3* positions,const float* ranges,unsigned lights,const Filmmaker::Environment::Vec3* staticPositions,const float* staticRanges,unsigned staticLights,Filmmaker::Environment::Vec3 sunDirection,Filmmaker::Environment::Matrix* matrices,unsigned* staticReady,ID3D11ShaderResourceView** atlas){
                    const bool own=g_bInOwnDraw;g_bInOwnDraw=true;
                    const unsigned rendered=Filmmaker::Environment::PrepareMapLightShadows(ctx,frame,positions,ranges,lights,staticPositions,staticRanges,staticLights,sunDirection,matrices,staticReady,atlas);
                    g_bInOwnDraw=own;return rendered;
                });
                Filmmaker::Environment::SetSkyVisibilitySource(&Filmmaker::Environment::SkyVisibilityMaps);
                Filmmaker::Environment::SetFogSceneTargetSource(&Filmmaker::RenderHdrCapture_AcquireSceneTargetSized);
                Filmmaker::Environment::SetViewmodelShadowPass(&Filmmaker::Environment::PrepareViewmodelSunShadow);
                Filmmaker::Environment::SetGlassBeamShadowPass(&Filmmaker::Environment::PrepareGlassBeamShadows);
                Filmmaker::Environment::SetNativeMaterialHdrPass([](ID3D11DeviceContext* ctx,ID3D11RenderTargetView* target,ID3D11DepthStencilView* depth,ID3D11Texture2D* source,const Filmmaker::Environment::Frame& frame){
                    if(!Filmmaker::Environment::RendererReady())return false;
                    const bool own=g_bInOwnDraw;g_bInOwnDraw=true;
                    EnvironmentSmokeHandoff();
                    const bool drawn=Filmmaker::Environment::Render(ctx,target,depth,frame,g_ViewPort.MinDepth,g_ViewPort.MaxDepth,source);
                    g_bInOwnDraw=own;return drawn;
                });
            }
            Filmmaker::Environment::NoteAnimatedCasterReceiverProjection(g_EnvironmentFrame.worldToClip);
        });
    }
}

void RenderSystemDX11_EngineThread_BeforeRender() {
    g_RenderCommands.EngineThread_EndFrame();
    g_CampathDrawer.OnEngineThread_EndFrame();
}

bool RenderSystemDX11_EngineThread_HasNextRenderPass() {
    return g_AfxStreams.EngineThread_HasNextRenderPass();
}

void RenderSystemDX11_EngineThread_BeginNextRenderPass() {
    g_AfxStreams.EngineThread_BeginNextRenderPass();
}

void RenderSystemDX11_EngineThread_EndNextRenderPass() {
    g_AfxStreams.EngineThread_EndNextRenderPass();
}

void RenderSystemDX11_EngineThread_BeginMainRenderPass() {
    g_AfxStreams.EngineThread_BeginMainRenderPass();
}

void RenderSystemDX11_EngineThread_EndMainRenderPass() {
    g_AfxStreams.EngineThread_EndMainRenderPass();
}


void RenderSystemDX11_SupplyProjectionMatrix(const SOURCESDK::VMatrix & projectionMatrix) {
    g_EngineThread_ProjectionMatrix.Set(projectionMatrix);
}


CON_COMMAND(mirv_streams, "Access to streams system.")
{
    int argC = args->ArgC();
    const char * cmd0 = args->ArgV(0);

    if(2 <= argC)
    {
        const char * cmd1 = args->ArgV(1);

        if(0 == _stricmp(cmd1, "add")) {
            advancedfx::CSubCommandArgs subArgs(args, 2);
            g_AfxStreams.Console_Add(&subArgs);
            return;
        }
        else if(0 == _stricmp(cmd1, "edit")) {
            advancedfx::CSubCommandArgs subArgs(args, 2);
            g_AfxStreams.Console_Edit(&subArgs);
            return;

        }
        else if(0 == _stricmp(cmd1, "remove")) {
            advancedfx::CSubCommandArgs subArgs(args, 2);
            g_AfxStreams.Console_Remove(&subArgs);
            return;

        }
        else if(0 == _stricmp(cmd1, "print")) {
            g_AfxStreams.Console_Print();
            return;

        }          
        else if(0 == _stricmp(cmd1, "record"))
		{
			if(3 <= argC)
			{
				char const * cmd2 = args->ArgV(2);

				if(!_stricmp(cmd2, "name"))
				{
					if(4 <= argC)
					{
						char const * cmd3 = args->ArgV(3);
						g_AfxStreams.SetRecordName(cmd3);
						return;
					}

					advancedfx::Message(
						"mirv_streams record name <name> - Set record name to <name>.\n"
						"Current value: %s.\n",
						g_AfxStreams.GetRecordName()
					);
					return;
				}
				else
				if(!_stricmp(cmd2, "start"))
				{
					g_AfxStreams.RecordStart();
					return;
				}
				else
				if(!_stricmp(cmd2, "end"))
				{
					g_AfxStreams.RecordEnd();
					return;
				}
				else
				if(!_stricmp(cmd2, "format"))
				{
					if(4 <= argC)
					{
						char const * cmd3 = args->ArgV(3);

                        if(0 == _stricmp(cmd3, "bmp")) g_AfxStreams.SetFormatBmpNotTga(true);
                        else if(0 == _stricmp(cmd3, "tga")) g_AfxStreams.SetFormatBmpNotTga(false);
                        else advancedfx::Warning("Error: Invalid format %s\n.", cmd3);

						return;
					}

					advancedfx::Message(
						"mirv_streams record format tga|bmp - Set record format to tga or bmp.\n"
						"Current value: %s.\n",
						g_AfxStreams.GetFormatBmpNotTga() ? "bmp" : "tga"
					);
					return;
				}
				else if (0 == _stricmp(cmd2, "screen"))
				{
					advancedfx::CSubCommandArgs subArgs(args, 3);

					g_AfxStreams.Console_RecordScreen(&subArgs);
					return;
				}
				else
				if (!_stricmp(cmd2, "startMovieWav"))
				{
					if (4 <= argC)
					{
						char const * cmd3 = args->ArgV(3);
						g_AfxStreams.SetStartMovieWav(0 != atoi(cmd3));
						return;
					}

					advancedfx::Message(
						"mirv_streams record startMovieWav 0|1 - Whether to record WAV audio (1) or not (0).\n"
						"Current value: %s.\n",
						g_AfxStreams.GetStartMovieWav() ? "1" : "0"
					);
					return;
				}
				else if (!_stricmp(cmd2, "fps")) {
					if (4 <= argC)
					{
						char const* cmd3 = args->ArgV(3);
						if (0 == _stricmp(cmd3, "default")) {
							g_AfxStreams.SetOverrideFps(false);
							return;
						}
						else if (!StringIsAlphas(cmd3)) {
							g_AfxStreams.SetOverrideFpsValue((float)atof(cmd3));
							g_AfxStreams.SetOverrideFps(true);
							return;
						}
					}

					advancedfx::Message(
						"mirv_streams record fps default|<fValue>\n"
					);
					if (g_AfxStreams.GetOverrideFps()) {
						advancedfx::Message(
							"Current value: %f\n", g_AfxStreams.GetOverrideFpsValue()
						);
					}
					else {
						advancedfx::Message(
							"Current value: default\n"
						);
					}
					return;
				}
                else if (!_stricmp(cmd2, "campath"))
				{
					char const* cmd3 = args->ArgV(3);
					if (4 <= argC)
    				{
      				    char const * cmd3 = args->ArgV(3);
            			if (!_stricmp("enabled", cmd3))
            			{
              				if (5 <= argC)
             				{
                				char const * cmd4 = args->ArgV(4);
               					g_AfxStreams.SetCampathAutosave(0 != atoi(cmd4));
                				return;
              				}

              				advancedfx::Message(
                				"mirv_streams record campath enabled 0|1 - Disable (0) or enable (1).\n"
                				"Current value: %i\n", g_AfxStreams.GetCampathAutosave() ? 1 : 0
              				);

              				return;
            			} 
       				}		
          			advancedfx::Message(
           				"mirv_streams record campath enabled [...]\n"
          			);
          			return;
				}
				else if (!_stricmp(cmd2, "cam"))
				{
					char const* cmd3 = args->ArgV(3);
					if (4 <= argC)
    				{
      				    char const * cmd3 = args->ArgV(3);
            			if (!_stricmp("enabled", cmd3))
            			{
              				if (5 <= argC)
             				{
                				char const * cmd4 = args->ArgV(4);
               					g_AfxStreams.CamExport_set(0 != atoi(cmd4));
                				return;
              				}

              				advancedfx::Message(
                				"mirv_streams record cam enabled 0|1 - Disable (0) or enable (1).\n"
                				"Current value: %i\n", g_AfxStreams.CamExport_get() ? 1 : 0
              				);

              				return;
            			} 
       				}		
          			advancedfx::Message(
           				"mirv_streams record cam enabled [...]\n"
          			);
          			return;
				}
			}

			advancedfx::Message(
				"mirv_streams record name [...] - Set/get record name.\n"
				"mirv_streams record start - Begin recording.\n"
				"mirv_streams record end - End recording.\n"
				"mirv_streams record format [...] - Set/get file format.\n"
				"mirv_streams record fps [...] - Allows to override input FPS for games where we can not detect it (not needed for CS:GO).\n"
			);
			advancedfx::Message(
				"mirv_streams record screen [...] - Controls capturing the game content drawn to screen right before being presented.\n"
				"mirv_streams record startMovieWav [...] - Controls WAV audio recording.\n"
			);
			advancedfx::Message(
				"mirv_streams record cam [...] - Controls the camera motion data capture output (can be imported with mirv_camio).\n"
                "mirv_streams record campath [...] - Save current campath into take folder (if not empty).\n"
			);
			return;
		}
		else if (0 == _stricmp("settings", cmd1))
		{
			advancedfx::CSubCommandArgs subArgs(args, 2);
			advancedfx::CRecordingSettings::Console(&subArgs);
			return;
		}        
    }

    advancedfx::Message(
		"mirv_streams add [...] - Add a stream.\n"
		"mirv_streams edit [...] - Edit a stream.\n"
		"mirv_streams remove [...] - Edit a stream.\n"
		"mirv_streams print - Print current streams.\n"
	);


	advancedfx::Message(
		"mirv_streams record [...] - Recording control.\n"
	);

	advancedfx::Message(
		"mirv_streams settings [...] - Recording settings.\n"
    );
}

CON_COMMAND(mirv_reshade, "Control ReShade's effects in the scene and in renders (needs mvm_reshade_state.addon64).")
{
    if (!g_ReShadeAdvancedfx.IsConnected()) {
        advancedfx::Warning(g_ReShadeAdvancedfx.IsReShadeLoaded()
            ? "AFXERROR: ReShade is loaded but mvm_reshade_state.addon64 is not beside it. Start CS2 from the launcher with Use DLSS 5 on.\n"
            : "AFXERROR: ReShade is not loaded. Start CS2 from the launcher with Use DLSS 5 on.\n");
        return;
    }

    int argc = args->ArgC();
    const char * cmd0 = args->ArgV(0);

    if (2 <= argc)
    {
        char const* cmd1 = args->ArgV(1);

        if (0 == _stricmp("enabled", cmd1)) {
            if (3 <= argc) {
                bool bDoEnableReShade = 0 != atoi(args->ArgV(2));
                if(g_bEngine_ReShade_Enabled != bDoEnableReShade) {
                    g_bEngine_ReShade_Enabled = bDoEnableReShade;

                    auto & pRenderPassCommands = g_RenderCommands.EngineThread_GetCommands();
                    {
                        auto & queue = pRenderPassCommands.BeginReliable;
                        queue.Push([bDoEnableReShade](){
                            g_bEnableReShade = bDoEnableReShade;
                        });
                    }
                }
                return;
            }

            advancedfx::Message(
                "%s enabled 0|1 - Enable / disable reshade addon.\n"
                "Current value: %s\n"
                , cmd0
                , g_bEngine_ReShade_Enabled ? "1" : "0"
            );
            return;
        } else if(0 == _stricmp("depthCompositeSmoke", cmd1)) {
            static bool s_bDepthCompositeSmoke = true;
            if(3 <= argc) {
                bool bNewVal = 0 != atoi(args->ArgV(2));
                if(s_bDepthCompositeSmoke != bNewVal) {
                    s_bDepthCompositeSmoke = bNewVal;
                    auto & pRenderPassCommands = g_RenderCommands.EngineThread_GetCommands();
                    {
                        auto & queue = pRenderPassCommands.BeginReliable;
                        queue.Push([bNewVal](){
                            g_bReShadeCompositeSmoke = bNewVal;
                        });
                    }                    
                }
                return;
            }

            advancedfx::Message(
                "%sdepthCompositeSmoke 0|1 - Whether to composite smoke depth (1) or not (0).\n"
                "Current value: %i\n"
                , cmd0
                , s_bDepthCompositeSmoke ? 1 : 0
            );
            return;
        } else if(0 == _stricmp("forceFullResSmoke", cmd1)) {
            if(3 <= argc) {
                g_bEngine_ReShade_FoceSmokeFullresPass = 0 != atoi(args->ArgV(2));
                return;
            }

            advancedfx::Message(
                "%s forceFullResSmoke 0|1\n"
                "Current value: %i\n"
                , cmd0
                , g_bEngine_ReShade_FoceSmokeFullresPass ? 1 : 0
            );
            return;
        }
    }

    advancedfx::Message(
        "%s enabled [...].\n"
        , cmd0
    );
    advancedfx::Message(
        "%s depthCompositeSmoke [...].\n"
        , cmd0
    );
    advancedfx::Message(
        "%s forceFullResSmoke [...].\n"
        , cmd0
    );
}

/*CON_COMMAND(__mirv_test_object_desc, "")
{
    if(2<= args->ArgC()) {
        g_ObjectDesc = args->ArgV(1);
    }
}*/

/*CON_COMMAND(__mirv_test_20250125, "")
{
    if(3<= args->ArgC()) {
        g_ViewName = args->ArgV(1);
        g_ViewPass = args->ArgV(2);
    }
}*/

CON_COMMAND(__mirv_debug_scenesystem_rendercontexts, "")
{
    int argc = args->ArgC();
    const char * cmd0 = args->ArgV(0);

    if(2 <= argc) {
        g_iRenderContextDebug = atoi(args->ArgV(1));
        return;
    }

    advancedfx::Message(
        "%s 0|1\n"
        "Current value: %i\n"
        , cmd0, g_iRenderContextDebug);
}
