#pragma once
#ifndef AFX_RT_LIGHTING_PIPELINE_H
#define AFX_RT_LIGHTING_PIPELINE_H

// ============================================================================
// RtLightingPipeline.h — Unified Replacement RT Lighting Pipeline Orchestrator
//
// Owns and coordinates ALL 11 SourceMVM DXR 1.1 replacement lighting modules
// behind a minimal surgical facade for RenderSystemDX11Hooks.cpp,
// FilmmakerCommand.cpp, and EnvironmentScene.cpp:
//
//   Phase 0 : RtDxrContext, RtRayScene (MVMCAST8 + DeformFoliage + RtDebugView + hot-reload)
//   Phase 1 : RtSuppression (Layer 0/1/2 + GlassGBuffer + Stage A-F),
//             RtGBuffer (NativeGBufferProgram + Resolve + Static/Dyn MVs),
//             RtHdriSky + RtDisplayBlit (HDRI/Hillaire + AutoExp + Karis Bloom/Halation + AgX/ACES)
//   Phase 2 : RtMaterialOverride (wetness/puddles/clearcoat/cavity/SSS),
//             RtDirectLight (DXR soft sun SIGMA + ReSTIR DI + WorldLightGrid),
//             RtActorSkin + RtDenoiser (Tier-1 skinning + SVGF/NRD + offline accum)
//   Phase 3 : RtGlobalIllum (SHaRC 2M + Air L1 SH 512x96 atlas + ReSTIR GI),
//             RtReflections (Hi-Z SSR + DXR reflections + RtDynTexAtlas + RtGlassPass)
//   Phase 4 : RtVolumetrics (Sync A SmokeDirectAtlas + Sync B 1/4-checkerboard froxels +
//             MBOIT/Glass depth-split + DXR 0x67 roof-occluded rain & wind debris)
//
// Header hygiene: 100% <windows.h> (no NOMINMAX) & /W4 /WX safe.
// ============================================================================

#include "RtLightingAbi.h"
#include "RtSuppression.h"
#include "RtGBuffer.h"
#include "RtDenoiser.h"

#include <d3d11.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace Filmmaker::Environment {
struct Frame;
struct OcclusionMesh;
struct RtVisualScene;
}

namespace Filmmaker::RtLighting {

class RtDxrContext;
class RtRayScene;
class RtHdriSky;
struct RtHdriSettings;
struct RtLightTuning;
struct RtViewmodelStreamDesc;
struct RtActorFrameSnapshot;

// Active rendering mode controlled via `mirv_rt mode <...>`
enum class RtPipelineMode : uint32_t {
    Off          = 0u, // Zero-cost bypass; restores all CS2 native lighting & evicts idle targets
    DebugAlbedo  = 1u, // Phase 0: DXR 1.1 VPK PBR albedo ray trace -> DisplayBlit
    DebugNormal  = 2u, // Phase 0: DXR 1.1 world normals ray trace -> DisplayBlit
    DebugMat     = 3u, // Phase 0: DXR 1.1 material class / glass / foliage masks -> DisplayBlit
    GBuffer      = 4u, // Phase 1: Native suppression + raw unlit PBR G-Buffer + HDRI sky backdrop
    Direct       = 5u, // Phase 2: G-Buffer + MaterialOverride + ActorSkin + DXR Sun + ReSTIR DI + Denoiser
    Rtgi         = 6u, // Phase 3a: Direct + SHaRC + Air Ambient L1 SH + ReSTIR GI
    Reflections  = 7u, // Phase 3b: Rtgi + Hi-Z SSR + DXR Reflections + Sparse Glass
    Full         = 8u, // Phase 4: Complete replacement renderer (+ Froxel Volumetrics + Rain + Debris)
};

// Bitmask of currently initialized & ready subsystems (for `mirv_rt status`)
inline constexpr uint32_t kRtModDxrContext       = 1u << 0;
inline constexpr uint32_t kRtModRayScene         = 1u << 1;
inline constexpr uint32_t kRtModGBuffer          = 1u << 2;
inline constexpr uint32_t kRtModHdriSky          = 1u << 3;
inline constexpr uint32_t kRtModDisplayBlit      = 1u << 4;
inline constexpr uint32_t kRtModMaterialOverride = 1u << 5;
inline constexpr uint32_t kRtModDirectLight      = 1u << 6;
inline constexpr uint32_t kRtModActorSkin        = 1u << 7;
inline constexpr uint32_t kRtModDenoiser         = 1u << 8;
inline constexpr uint32_t kRtModGlobalIllum      = 1u << 9;
inline constexpr uint32_t kRtModReflections      = 1u << 10;
inline constexpr uint32_t kRtModVolumetrics      = 1u << 11;
inline constexpr uint32_t kRtModAiDenoiser       = 1u << 12;

// ============================================================================
// RtLightingPipeline — Unified Facade & Lifecycle Orchestrator
// ============================================================================
class RtLightingPipeline {
public:
    // Singleton accessor for CS2 hook sites (also directly constructible for tests).
    static RtLightingPipeline& Instance();

    RtLightingPipeline();
    ~RtLightingPipeline();

    RtLightingPipeline(const RtLightingPipeline&) = delete;
    RtLightingPipeline& operator=(const RtLightingPipeline&) = delete;

    // ------------------------------------------------------------------------
    // Lifecycle & Scene Hooks
    // ------------------------------------------------------------------------
    bool Initialize(ID3D11Device* d3d11Device, const wchar_t* shaderDir = nullptr);
    void Shutdown();
    bool OnResize(uint32_t width, uint32_t height);

    bool OnMapLoaded(const Environment::OcclusionMesh& mesh);
    bool OnMapLoaded(const Environment::RtVisualScene& rtScene, const std::string& contentKey = {});
    void OnMapUnloaded();

    // Main thread, every frame: whether a real map is loaded, as opposed to the main menu. Without one
    // there is no ray geometry to light with, so the replacement stands down and the picture stays
    // native. The user's mode is kept and takes effect again on the next map.
    void SetMapLoaded(bool loaded);

    // Main-thread per-frame hook (Layer 0 takeover/restore, Tier-1 actor snapshots,
    // Environment/Relight light & smoke snapshots). Returns this engine frame's actor poses (null when
    // there are none). The caller sends them down the render command queue with the frame's camera and
    // hands them to PublishActorPoses there: the engine thread runs ahead, so publishing them directly
    // would pose the shadows one frame ahead of the picture.
    std::shared_ptr<RtActorFrameSnapshot> RunMainThreadFrame(float dt, const Environment::Frame* envFrame = nullptr);
    // Render thread, before that frame's OnBeginFrame.
    void PublishActorPoses(std::shared_ptr<RtActorFrameSnapshot> poses);

    // ------------------------------------------------------------------------
    // D3D11 Detour Hooks (Zero-allocation hot paths)
    // ------------------------------------------------------------------------
    void NotePixelShaderCreated(ID3D11PixelShader* ps, const void* bytecode, size_t bytes);
    void NoteVertexShaderCreated(ID3D11VertexShader* vs, const char* debugName);
    void NoteBufferMutation(ID3D11Resource* resource);
    void NoteBufferDestroyed(ID3D11Resource* resource);

    // Stack-only RAII per-draw scope combining Layer 1/2 suppression + GlassGBuffer
    // redirect + RtGBuffer 5-RTV MRT capture (zero heap allocations per draw).
    class DrawScope {
    public:
        DrawScope(RtLightingPipeline* owner, ID3D11DeviceContext* ctx, const RtGBufferDrawDesc* gbufHint);
        ~DrawScope();

        DrawScope(const DrawScope&) = delete;
        DrawScope& operator=(const DrawScope&) = delete;

        bool Active() const { return m_suppression.Active() || m_gbufState.active; }
        bool ShouldSkipDraw() const { return m_suppression.ShouldSkipDraw(); }
        DrawRoute Route() const { return m_suppression.Route(); }
        bool CapturingViewmodel() const { return m_gbufState.active && m_suppression.Classification().isViewmodel; }

    private:
        RtLightingPipeline*       m_owner = nullptr;
        ID3D11DeviceContext*      m_ctx = nullptr;
        DrawSuppressionScope      m_suppression;
        RtGBuffer::DrawScopeState m_gbufState{};
    };

    // Convenience helper (or construct DrawScope directly on stack).
    bool NeedsDrawHooks() const;

    // ------------------------------------------------------------------------
    // Frame Boundary Callbacks (Render Thread, Stage A -> F)
    // ------------------------------------------------------------------------
    void OnBeginFrame(
        ID3D11Device* device,
        ID3D11DeviceContext* ctx,
        const RtLightingFrameParams& frameParams,
        uint32_t msaaCount = 1u,
        uint32_t msaaQuality = 0u);

    // Sync A (post-opaque + viewmodel, pre-MBOIT smoke & glass):
    //   Resolves G-Buffer -> SyncA_Begin -> ActorSkin/Foliage/TLAS -> MaterialOverride ->
    //   DirectLight -> RTGI -> Reflections(Pre) -> Denoiser -> Reflections(Resolve) ->
    //   SkyBackdrop -> SmokeDirectAtlas -> SyncA_End -> ClearGlassGBuffer.
    // Returns true if Sync A executed for the active RT pipeline.
    // `coatSurfaces` may change the resolved surfaces before the first ray (lying snow and sand).
    using SurfaceCoater = std::function<void(const RtGBufferSurfaces&, const RtLightingFrameParams&)>;
    // The colour and amount of that snow or sand for what rays hit. Call before OnBeforeMaybeDrawSmoke, same thread.
    void SetGroundCover(float r, float g, float b, float amount);
    bool OnBeforeMaybeDrawSmoke(
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* sceneEmissiveTex = nullptr,
        ID3D11Texture2D* sceneDepthTex = nullptr,
        bool nativeCompressedHdr = false,
        uint32_t usedDepthW = 0u,
        uint32_t usedDepthH = 0u,
        const std::vector<RtGBufferDynamicStream>* dynamicStreams = nullptr,
        const RtViewmodelStreamDesc* viewmodel = nullptr,
        const SurfaceCoater& coatSurfaces = {});

    // Triggered from New_PSSetShader: detects Stage E post_process.vfx_ps intercept.
    bool OnPixelShaderBound(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps);

    // Sync B (at first post_process.vfx_ps bind before UI):
    //   - Path A (Pure Raster + GI / Eevee, RT_FEAT_RT_POSTPROCESS == 0): injects Sync A
    //     RTGI bounce into CS2's linear HDR stageDHdr (PS t12) via RtDisplayBlit::InjectEeveeGi,
    //     binds it back to PS t12, and returns false so CS2 executes its native post_process.vfx_ps!
    //   - Path B (Hybrid / Full / Offline / Eevee+RT Post):
    //     PublishGlassDepthForSyncB -> SyncB_Begin -> DebrisSimAndBlas -> Froxels /
    //     RtStageDNativeMergeCS -> Sparse Glass RT -> Rain & Debris -> AgX/ACES/CAS ->
    //     DisplayBlit onto CS2's bound RTV0, returning true to skip native post_process.
    bool OnTonemapIntercept(
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* stageDSceneHdrTex = nullptr,
        ID3D11Texture2D* smokeAbsorbanceTex = nullptr,
        ID3D11ShaderResourceView* smokeAbsorbanceSrv = nullptr);

    // Wall-clock dt override for paused-demo orbit auto-exposure adaptation (#328/#340).
    void SetWallClockDt(float realDt);

    void OnBeforeUi(ID3D11DeviceContext* ctx);
    void EndPresent(ID3D11DeviceContext* ctx);

    // ------------------------------------------------------------------------
    // Console Command Handler (`mirv_rt ...`) & Live Shader Hot-Reload
    // ------------------------------------------------------------------------
    // Handles all `mirv_rt` subcommands:
    //   engine <off|raster_gi|eevee|hybrid|full|offline|cycles>
    //   feat <shadows|sun|local_lights|rtgi|reflections|glass|volumetrics|sky|post|reset|0x..> [0|1|on|off]
    //   mode <off|debug_albedo|debug_normal|debug_mat|gbuffer|direct|rtgi|reflections|full>
    //   preset <perf|balanced|high|offline>
    //   denoiser <auto|dlss_rr|fsr_rr|svgf_v2> | denoiser_quality <dlaa|quality|balanced|performance|ultra_performance>
    //   gi_spp <1..4|auto> | sharpness <0..1> | denoiser_detail <0..1>
    //   hdri <golden|storm|overcast|path>
    //   sun <yaw> <pitch>
    //   sky_rot <deg>
    //   wetness <0..1> | puddles <0..1> | rain <0..1> | fog <0..1> | debris <0..1>
    //   tonemap <agx|agx_punchy|aces|neutral>
    //   exposure <ev|auto>
    //   rain_engine <engine|dxr>
    //   offline_spp <1..64> | shutter_subframes <1..16> | shutter_angle <0..360> | shutter_kernel <box|tent|trapezoid>
    //   progressive <on|off>
    //   reload_shaders [dir]
    //   status
    bool HandleCommand(const char* args, std::string* outReply = nullptr);

    // Reloads compiled SM 6.5 .cso/.dxil shaders from disk (<50 ms, zero CS2 restart).
    bool ReloadShadersFromDisk(const wchar_t* dxilDir = nullptr, std::string* outReply = nullptr);

    // ------------------------------------------------------------------------
    // GUI State Mirror & Rain Engine Mode (#252 / User Request #17)
    // ------------------------------------------------------------------------
    // Appends comma-prefixed JSON members for Ui/Host/ModelLook.cpp (`FillLookModel`).
    void AppendStateJson(std::ostringstream& o) const;
    bool UseExistingEngineRain() const;
    void SetUseExistingEngineRain(bool useEngine);

    // ------------------------------------------------------------------------
    // Phase 6 Offline Multi-SPP, Physical Shutter, Progressive & EXR Tee (#250)
    // ------------------------------------------------------------------------
    void BeginOfflineJob(const RtOfflineShutterPlan& plan);
    void EndOfflineJob();
    void SetOfflineSubFrame(uint32_t subFrameIndex);
    bool ShouldSuppressCurrentSubFrameEmission() const;
    bool OfflineJobActive() const;
    RtOfflineShutterPlan CurrentOfflinePlan() const;

    // Multi-pass temporal history guard (passOrdinal > 0 => WorldOnly/PlayersOnly/Depth extra pass).
    void SetPassOrdinal(uint32_t passOrdinal);
    uint32_t PassOrdinal() const;

    // Interactive paused studio progressive path-tracing preview (`mirv_rt progressive on|off`).
    void SetProgressiveEnabled(bool enabled);
    bool ProgressiveEnabled() const;

    // Demand-allocated 1x RGBA16F SHARED_NTHANDLE pre-tonemap linear HDR surface for
    // RenderHdrCapture EXR sequences & `hdrgrab` (0 MiB during normal playback).
    ID3D11Texture2D* LinearHdrExportD3D11Tex() const;

    // ------------------------------------------------------------------------
    // State, Engine Mode, Feature Flags & Interop Accessors
    // ------------------------------------------------------------------------
    void SetEngineMode(uint32_t engineMode);
    uint32_t EngineMode() const;
    void SetFeatureMask(uint32_t featureMask, bool markUserOverride = true);
    void SetFeatureEnabled(uint32_t featureBit, bool enabled);
    uint32_t FeatureMask() const;
    uint32_t EffectiveFeatureMask() const;
    bool ReplacesNativeTonemap() const;
    bool EeveeInjectRanThisFrame() const;
    bool OwnsHeightFog() const noexcept;

    void SetMode(RtPipelineMode mode);
    RtPipelineMode Mode() const;
    void SetQualityPreset(uint32_t preset);
    uint32_t QualityPreset() const;

    bool IsActive() const;
    bool IsInitialized() const;
    uint32_t ReadyModuleMask() const;

    // Sync A D3D11 SRVs exposed for CS2 Stage D NativeSmokeProgram lighting
    ID3D11ShaderResourceView* SmokeDirectAtlasD3D11Srv() const;
    ID3D11ShaderResourceView* AirAmbientSharedD3D11Srv() const;
    ID3D11ShaderResourceView* DebugViewD3D11Srv() const;

    // The sky and light as set on the Ray Tracing card, without any timeline key applied.
    void AuthoredLook(RtHdriSettings& sky, RtLightTuning& light) const;
    // The sun Ray Tracing lights the frame with (keys included). False, and nothing written, while it
    // is off or lights from a picture sky.
    bool ActiveSunAngles(float& elevationDeg, float& azimuthDeg) const;

    std::string StatusSummary() const;
    std::string LastError() const;

    // Direct subsystem accessors for advanced integration / tests
    RtDxrContext* GetDxrContext();
    RtRayScene*   GetRayScene();
    RtGBuffer*    GetGBuffer();
    RtHdriSky*    GetHdriSky();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Pure string / bitmask helpers for `mirv_rt engine` / `mode` / `preset` / `feat`
const char* RtPipelineModeName(RtPipelineMode mode) noexcept;
const char* RtQualityPresetName(uint32_t preset) noexcept;
const char* RtEngineModeName(uint32_t engineMode) noexcept;
uint32_t RtDefaultFeatureMaskForEngine(uint32_t engineMode, uint32_t qualityPreset = RT_QUALITY_BALANCED) noexcept;
uint32_t RtNativeGBufferKeepMask(uint32_t featureMask, bool volActive) noexcept;

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_LIGHTING_PIPELINE_H
